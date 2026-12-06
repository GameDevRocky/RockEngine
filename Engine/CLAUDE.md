# Engine (`RockEngineCore`)

The runtime core. **No Qt here** — pure C++20 + OpenGL/glad, Box2D, yaml-cpp, glm, pybind11.
Headers in `Engine/include/engine/...` (use the `engine/` include prefix), sources mirror them
in `Engine/src/`.

## Runtime model

The whole engine is built from `RuntimeObject`s living inside a `Container`.

- **`RuntimeObject`** (`include/engine/core/RuntimeObject.hpp`) — base for everything with a
  lifecycle. Lifecycle phases are a `State` enum with virtual hooks:
  `Deserialize → Init → PostInit → Awake → Start → Update → Shutdown`. Holds cached pointers
  to the core systems (registry, timeManager, physicsSystem, etc.). Extends `Serializable`.
- **`System`** — a `RuntimeObject` that lives in a Container's system list. One per type per
  container: Registry, TimeManager, InputManager, PhysicsSystem, SceneManager,
  SelectionManager, LayerManager, TagManager, FileWatcherSystem.
- **`Container`** (`include/engine/core/Container.hpp`) — owns a set of Systems, resolved by
  type via `FindSystem<T>()`. Has a `Mode` (Editor / Runtime / Paused) and drives the
  lifecycle across all its systems.
- **`Engine`** (singleton, `src/Engine.cpp`) — owns two containers:
  - `editorContainer` — always live, edit-time world.
  - `runtimeContainer` — a `Copy()` of the editor container, created on `EnterPlayMode()`
    and destroyed on `ExitPlayMode()`. **Play mode = deep-copy the editor world, run it,
    throw it away.** Key invariant: runtime mutations never touch editor state.
  - `activeContainer` points at whichever is current.

`EnterPlayMode()` and `ExitPlayMode()` switch worlds synchronously on the main thread and
ignore requests from the wrong active world. The editor owns deferred requests and loading
feedback; the player calls `EnterPlayMode()` directly.

**Object identity across play mode.** The editor object and its play-mode copy share a
stable ID but have different addresses. Callbacks that are meant to act on whichever
world is active should capture the ID and resolve it through `Registry::GetRuntimeRegistry()`
when invoked. That lookup follows `Engine::GetActiveContainer()`. Capturing an editor-world
pointer instead can make a play-mode callback act on the editor object.

`Registry::Register()` uses this pattern for `SHUTDOWN_EVENT`. On `ExitPlayMode()`, the
runtime container shuts down before `activeContainer` switches back to the editor, so the
callback still resolves the play-mode instance during teardown. Preserve that behavior
when redesigning callbacks, destruction, or play-mode transitions.

`Engine::Update()` (called every frame by the editor's vsync-driven frame loop, or by
`PlayerApp`'s loop in a shipped game) ticks `activeContainer`.

`TimeManager` keeps separate simulation and wall clocks. `DeltaTime()` and `ElapsedTime()`
are scaled by `timeScale` and freeze while the runtime container is paused;
`UnscaledDeltaTime()` and `UnscaledTime()` continue from the monotonic wall clock. A manual
paused `StepFrame()` advances scaled time by exactly one fixed step without altering the
unscaled clock.

Lifecycle traversal is snapshot-based because component callbacks are allowed to mutate the
world. `Scene` snapshots root ids and re-resolves each root; `GameObject::recurseTopDown` and
`recurseBottomUp` snapshot their resolved child pointers before invoking more game code. Never
range-for directly over the references returned by `Scene::GetRootObjects()` or
`GameObject::ChildObjects()` across a callback: a spawn, destroy, reparent, or a later cache
query can bump the registry generation, clear that same cache, and invalidate the iterator.

New colliders use fixed dimensions in world units instead of measuring SpriteRenderers: boxes
start at 32×32, circles at radius 16, and capsules at 16 wide by 32 tall. One world unit is one
render pixel; Box2D uses 32 world units per meter through `PixelsPerMeter` in
`EngineUtils::RenderUtils`.

`ChainCollider` stores ordered local points and creates a one-sided Box2D chain. It can be
open or closed, and reversing its point order flips the collision side. Open paths add
internal ghost points so the authored end edges collide. If the collider creates its own
RigidBody, that body defaults to static; an existing RigidBody retains its type. Chains
have no solid interior or sensor mode. `GenerateFromSprite()` traces the outer alpha
boundary of the attached SpriteRenderer's sprite, accounting for UV crop, pivot, and flips.
Its alpha threshold is an authoring property that is also serialized and copied. Sprite
outline simplification measures deviation from the original boundary along two arcs;
local repeated point deletion can erase every pixel corner and collapse detailed art.
Point edits, path closure, and side direction survive scene serialization and play-mode copy.

## AppMode — editor process vs. shipped game

`Engine::SetAppMode(AppMode::Editor | AppMode::Player)`, **called before `Init()`** (it decides
which systems get built, so a later call is refused). Defaults to `Editor`, so anything that
never calls it is unchanged. `RockEnginePlayer`'s `main()` is the only caller that sets `Player`.

**This is not `Container::Mode`, and the distinction matters.** `Container::Mode`
(Editor/Runtime/Paused) describes *a world*; `AppMode` describes *the process*. They are
orthogonal — a shipped game's container is still `Mode::Runtime`, reached by the same
`EnterPlayMode()` deep copy the editor's Play button uses. `AppMode` deliberately does **not**
live on `Container`, which would both conflate the two and get it deep-copied by
`Container::Copy()` for a value that can never change. It belongs with
`Renderer`/`AudioEngine`/`GamepadService`: process-global, no per-world identity.

What `AppMode::Player` turns off, and why — every item writes to the asset tree, and a real
install (Program Files, a Steam library) is usually read-only:

- **`UndoSystem`** and **`FileWatcherSystem`** are not added to the container. `FileWatcherSystem`
  tails `Domain/sandbox/scripts` for hot-reload and is the only reason `requirements.txt`
  contains `watchdog` — skipping it is what lets the shipped Python bundle be stdlib-only.
  `SelectionManager` is *kept*: it is nearly free, and `ExitPlayMode` and several bindings
  resolve it.
- **`AssetMetaService::ScanAndGenerate`** is skipped in `Renderer::EnsureInitialized` — metas are
  authoring output, baked at build time.
- **`AssetManager`'s auto-save** is never armed. Otherwise a script nudging a material property,
  or a Font finishing its atlas bake, would rewrite the meta file inside the install.
- **`Console`** gains a stdout/stderr sink, because nothing subscribes to it without the editor
  and messages would otherwise vanish into a map no one reads.

Exposed to scripts as `Application.is_editor` / `Application.is_player`
(`Domain/lib/api/systems/application_system.py`), mirroring Unity's `Application.isEditor`.

## Background jobs

`JobSystem` starts six reusable OS worker threads and dispatches background work
from one queue. It adds workers when queued work exceeds idle capacity, up to
`MaxWorkerCount()` (the reported logical CPU count, with a floor of six). Idle
workers wait without polling and are joined at shutdown. The limit excludes the
main thread and does not pin workers to CPU cores.

Worker functions may overlap and complete out of submission order. They must
not rely on the old single-worker serialization or access main-thread-only
engine state. Main steps and completion callbacks still run through `Pump()` on
the main thread; jobs without a worker do not consume a pool slot.

`JobSystem` owns each live record through a raw pointer in `activeJobs`; the
scheduling queues only borrow records. On completion, `Finish()` stores a
`JobStatus` value in the bounded inactive history, removes the live record, and
deletes it after the completion callbacks return. Shutdown joins the workers
before deleting remaining records and defers deletion until `Pump()` unwinds
if called from a main step or completion callback. GUI snapshots copy
`JobStatus` values and never extend the lifetime of a record.

## Observable (event system)

Base of almost everything — `Serializable` extends `Observable`, so every RuntimeObject /
System / Component is an event source.
(`include/engine/core/Observable.hpp`, `src/core/Observable.cpp`)

- `Event` is a `std::uint64_t`. Reserved: `ANY_EVENT = 0`, `ALL_EVENT = UINT64_MAX`.
- `CreateEvent()` hands out a process-unique id from an atomic counter (starts at 1). Declare
  events as `static inline const Event FOO_EVENT = Observable::CreateEvent();`.
- A `Callback` wraps a `std::function` returning `bool`, has a unique int id, in two forms:
  `bool()` and `bool(std::any)` (payload-carrying).

**Subscribe** — `Subscribe(lambda, event = ANY_EVENT)` returns an int id (for
`Unsubscribe(id)`). `ANY_EVENT` (default) receives every notify on that object, `ALL_EVENT`
broadcasts included; a specific id receives only that event (and `ALL_EVENT`).

**Notify** (`Notify(event = ANY_EVENT, data = {})`):
1. Copy the matching callbacks first (handlers may safely (un)subscribe during dispatch).
2. Matching: `ALL_EVENT` → all buckets; specific event → that event's subscribers **plus**
   `ANY_EVENT` subscribers; `ANY_EVENT` → only `ANY_EVENT` subscribers.
3. Execute each with `data`.
4. **A callback that returns `false` is auto-unsubscribed** — return `true` to persist,
   `false` for a one-shot handler. This is the core idiom.

**Gotchas** — `Notify(ALL_EVENT)` walks **every** bucket, so `ANY_EVENT` listeners *do* hear
it; the asymmetry runs the other way — a plain `Notify(ANY_EVENT)` reaches only `ANY_EVENT`
subscribers and never a specific event's. Payload is type-erased `std::any`; sender and
handler must agree on the type (commonly the object's string `id`, e.g.
`Notify(SHUTDOWN_EVENT, id)`).

## Serialization

YAML (yaml-cpp) throughout.

- **`Serializable`** (`include/engine/serialization/Serializable.hpp`) — `Serialize()` /
  `Deserialize(node)`, a string `id`, `GetTypeName()`, `Copy()`, and `Accept(IVisitor*)` for
  the visitor pattern (used by the editor inspector). Extends `Observable`.
- **`SerializableFactory`** — name → creator-function registry. Types register so
  `Create("TypeName")` rebuilds them from a `type:` field in YAML.
- **`Registry`** — runtime object registry/lookup.
- Component types register via `RegisterComponentTypes()` (`src/components/ComponentRegistrars.cpp`),
  called in `Engine::Init`.

Scenes are `.scene` YAML. There is no default/sample scene wired up — scenes load only via
drag-and-drop onto the hierarchy panel (`Editor/src/dock-widgets/HierarchyGui.cpp`). The only
scene checked into the repo is `Domain/sandbox/default.scene`.
Scene display names derive from the `.scene` filename. Scene YAML has no top-level `name`;
`Scene::SetPath()` updates the display name and notifies path/name observers.

`GameObject::active` is serialized per object and defaults to `true` when loading legacy scene
files without the field. Deserialization assigns it directly rather than calling `SetActive()`,
because components and hierarchy links have not yet been reconstructed at that stage.

`GameObject::component_ids` is an ordered sequence, not just an ownership list. Its order is
serialized, copied into play mode, displayed by the Inspector, and used by component lifecycle
iteration. Authoring reorder operations must go through `GameObject::MoveComponent` so its
resolved-component cache is invalidated and `COMPONENT_ORDER_CHANGED_EVENT` is emitted.

GameObject and Scene copies do not copy event subscribers. Registration and component initialization
install fresh subscriptions in the destination world. Registry shutdown handlers resolve their
own registry ID rather than the active world, since editor and runtime objects share IDs.

## Assets

- **`AssetManager`** (singleton, `include/engine/rendering/core/AssetManager.hpp`) — maps of
  Shader / Texture2D / Material / Sprite keyed by id, plus by-name lookups.
  `LoadFromDirectory()` scans recursively for meta files and registers them.
- File-backed `Resource::GetName()` derives from the descriptor filename. For a paired
  source/meta such as `foo.png.texture` it yields `foo`; a single-file resource strips its
  one extension. Asset YAML has no top-level `name`. Embedded sprites keep individual names
  because they share one texture descriptor. Editor renames retain resource ids and update
  loaded descriptor and source paths.
- **`AssetMetaService`** — generates "meta" descriptor files next to source assets:
  - `foo.png` → `foo.png.texture` (Texture2D)
  - `foo.glsl` → `foo.glsl.shader` (Shader) — one combined file, split by
    `#pragma vertex` / `#pragma fragment`
  - `foo.mat` → Material (already a definition file)
  - `.sprite` files describe Sprites.
  Meta files are YAML carrying a `type:` field for factory dispatch. IDs are the sanitized
  filename stem, UUID suffix only on collision. Safe to run every startup — skips existing.

New asset type → extend `AssetMetaService` (meta convention) and `AssetManager` (a `Load*`
+ storage map + `Get*` accessors). Asset *content* lives in `Domain/` — see its CLAUDE.md.

`TileMap` and `TileSet` are resources registered by `AssetManager`. A file-backed TileMap is a
lightweight shell at startup: its single YAML document contains metadata and cells, but startup
deserializes only metadata; cells load when a `TileMapEditor` acquires it. TileMaps contain
no TileSet reference. `TileMapEditor` stores independent TileMap and TileSet resource ids, resolves
both through `AssetManager`, and balances TileMap `Load()`/`Unload()` across its lifecycle. It
binds to the nearest Grid strictly above its GameObject: direct parent, grandparent, up to the
root. Grids on the same object, descendants, and siblings are excluded. Author a Grid parent
with TileMapEditor/TileMapRenderer children; neither component automatically creates a Grid.
`PostInit()` establishes the association after scene hierarchy initialization. It retains only
the Grid ID and subscription source IDs/tokens, with no Grid pointer or generation cache.
Ancestor component additions/removals, Grid shutdown, and parent changes anywhere along the
branch rebuild the association. `GRID_CHANGED_EVENT` carries the new Grid ID (empty when missing)
and the companion renderer receives `RENDER_CHANGED_EVENT`. The renderer resolves the editor's
association instead of maintaining a second binding. Subscriptions are rebuilt for play copies
and resolve the owning container ID, even when that world is inactive.
Removing a Grid falls back to the next ancestor, or suspends rendering/painting without removing
components or tile data. Adding a Grid or reparenting restores the association. Grid size/gap
define the layout; coordinate conversion, rendering, picking, and brush previews use the tilemap
child's world transform, including the inherited parent transform.
`TileId` is the compact value stored in a map cell (`0` is empty); `Tile` is the named sprite/rule
definition in a `TileSet`. TileSet YAML writes `tiles`, and TileMap cells write `tileId`.
Grid YAML stores both `cellSize` and `gapSize`; an omitted `gapSize` defaults to zero.
TileSet edits through `SetTile()` and `RemoveTile()` use the standard editor asset auto-save path.
Each Tile definition stores a default collision type (`None`, `Sprite`, `Grid`, or `Custom`, defaulting to
`None` for legacy files), and each auto-tile rule stores its own collider and output. Fixed output
uses one sprite, Random selects deterministically per cell from a sprite list, and Animation steps
through a sprite list using a deterministic speed in the authored min/max range. The optional
singleton `TileMapCollider` consumes the resolved rule through the same TileMapEditor/Grid
association. Grid collision uses cell bounds and merges adjacent cells only across zero-gap axes;
Sprite collision follows the rendered sprite rectangle and pivot. Custom collision uses a convex
polygon of 3–8 sprite-local points, scaled by the resolved sprite size and offset by its pivot;
without a resolved sprite it uses the grid cell size. Vertex coordinates stay within the
sprite bounds (each axis from -0.5 to 0.5); sprites larger than a cell can still produce a
collider larger than a cell.
Tile and rule polygons are serialized with their definitions; missing or invalid YAML polygons
fall back to a four-point box. Legacy out-of-bounds points are clamped when loaded, then
validated. Tile, TileSet, Grid, and reference-change events mark one dirty bit; `FixedUpdate()` rebuilds
at most once before the next physics step. A newly required RigidBody is static, while an existing
body type is preserved. Generated geometry is runtime state and is rebuilt for play-world copies.
`TileMapRenderer` is a serializable component beside `TileMapEditor`. It defaults to Native
sprite pixel sizing, with FillCell as an alternative; its sorting layer/order follow sprite
render sorting. It stores a material ID (default `m1` for older scenes), and ScenePass uses
that material's shader and uniforms for each tile with the tile sprite bound after the
material's own texture slots. TileMapRenderer serializes material, RGBA color tint
(white for legacy scenes), sizing, and sorting. Both batched and custom-shader tile
draws apply its color through `uColor`; TileMapEditor stores only
TileMap and TileSet ids. Adding either component requires the other, with defaults when the
companion is created. ScenePass and PickingPass share cell
geometry: the authored sprite pivot is placed at the transformed Grid cell center, with Grid
gap affecting cell stride. Eight-neighbor TileSet rules can ignore individual cells with `any`;
the most specific matching rule resolves before the default sprite. Rules are stored in an
ordered vector; equally specific matches use the first rule, and YAML preserves that order.
TileMap cell edits are saved after editor strokes and undo/redo; `SaveResource` reports write
success and only then clears TileMap dirty state. Grid sizes remain authored.
`TileDrawList::CollectVisible` resolves sparse cells to textured quads in both ScenePass
and PickingPass. It applies eight-neighbor rules with optional `any` cells and default sprite fallback, native
or Fill Cell dimensions, sprite pivots, tilemap transforms and Grid gaps, then culls and sorts the
visible cells. ScenePass reports missing TileSets, tile definitions, or sprite assets once
per component so an authored map with unresolved IDs does not fail silently.

## Collision layers

Collision layers belong to colliders and are independent of renderer sorting layers and GameObject tags.
`CollisionLayerConfig.config` stores stable IDs and Box2D category slots; the Runtime Bar's row order
is only for display. All layers interact by default. A collider may explicitly include or exclude
other layers. When the two colliders disagree, higher override priority wins; an exclusion wins a
tie. Layer overrides apply to solid contacts and sensor overlaps, without changing sensor mode.
Physics publishes a read-only snapshot of the affected shape rules before each step that needs it.

## Rendering

Rendering lifecycle lives entirely in Engine, **outside any `Container`** — render resources
have no per-world identity, so the editor and runtime containers (which share one screen and
one GL context) must not fight over ownership of a pipeline. The GL context itself still comes
from the editor's Qt `QOpenGLWidget`s (`AA_ShareOpenGLContexts` shares one context group across
all of them), but from the FBO inward, Engine owns everything.

**Ownership chain:** `Renderer` (`src/rendering/Renderer.cpp`, singleton — alongside
`AssetManager`) → owns one `RenderView` per viewport (`src/rendering/views/`:
`EditorRenderView`, `GameRenderView`) → each owns a `RenderPipeline`
(`src/rendering/pipelines/`, a list of `RenderPass`es plus a `RenderTarget`) and a resolved
`RenderCamera`. A Qt widget (`ViewportWidget` in Editor, and its `SceneViewGui`/`GameViewGui`
subclasses) only hosts a `RenderView` and hands it an FBO id + pixel size each frame — it never
touches GL beyond that.

**`Renderer::EnsureInitialized()`** is the one-time bootstrap: `gladLoadGL()`, the
`AssetManager` load, and the shared fullscreen-quad blit resources, all idempotent so whichever
viewport gets a GL context first does the work and every other viewport is a no-op.

**Camera: authored vs. resolved.** `Camera` (`src/components/Camera.cpp`) is a `Component` —
authored settings only (projection, orthoSize, clear flags/color, priority, target aspect,
viewport rect, culling mask, target texture id). Serialized, inspectable, scriptable, and
copyable across the play-mode container swap like any other component. It has **no GL, no
matrices, and no RenderCamera member** — viewport pixel dimensions belong to the view, not the
camera, so two views rendering the same camera at different sizes would otherwise fight over
one set of dims. `RenderCamera` is the **resolved** counterpart: everything a `RenderPass`
actually needs for one view for one frame (pose, matrices, clear settings, culling mask,
viewport rect, target aspect). Owned by a `RenderView`, never serialized. Each frame,
`RenderView::Render()` calls `UpdateCamera()` (a pull, not a push — see below) which resolves
the active camera and calls `Camera::ApplyTo(RenderCamera&)` to write settings + the
GameObject's world pose in. `GameRenderView` resolves via `Camera::GetMain()` (highest-priority
enabled `Camera` on an active GameObject, scanned across loaded scenes — a seam, not a
registered system; see the comment on `GetMain()` before reaching for a `CameraSystem`).
`EditorRenderView` instead owns an `EditorCamera : RenderCamera` — the Scene view's pan/zoom
navigation camera, deliberately **outside the ECS**: never serialized, never deep-copied, never
in the hierarchy.

Sync is a **pull at render time**, not a lifecycle hook: `SceneManager::Update` early-returns
while paused, and Qt can repaint without a `FrameTick` (expose/resize), so pushing camera state
from `Update()`/`LateUpdate()` would go stale. Pulling in `RenderView::Render()` has no
ordering dependency and is always correct — and it's why `Camera` needs no `Update()` override
at all.

**Letterboxing.** A camera's `targetAspect` (`<= 0` means "free" — fill the panel, which is
what the editor view always uses) drives `RenderView::ApplyTargetSizing()`: it fits the largest
rect of that aspect inside the panel, sizes the `RenderPipeline`'s `RenderTarget` to *that* (not
the panel), and `Present()` blits into the centered offset, clearing the rest black. Runs every
frame (not just on resize) since `targetAspect` can change live from the inspector.

- `src/rendering/core/`: Shader, Texture2D, Material, Sprite, Resource, GizmosManager,
  `RenderTarget` (FBO + color texture + depth renderbuffer; owned by `RenderPipeline`).
- Directional-light gizmo rays use fixed screen-pixel lengths, spacing, and arrowheads;
  their origin and orientation follow the light and Scene camera transforms, so
  orthographic zoom does not resize the arrows.
- `Texture2D::EnsureNormalMap()` lazily rebuilds dirty normal maps with a current GL context.
  The CPU generator decodes the source image, applies the per-texture height, blur, and
  Sobel/Scharr settings, and uploads the result to OpenGL for rendering. Only the recipe
  is serialized; generated pixels are not saved.
- MSDF text has separate unlit and lit assets. `text`/`msdf_text` remains the default;
  `text_lit`/`msdf_text_lit` is opt-in and consumes the same LightBlock and shadow atlas as
  lit sprites while retaining TextRenderer-owned fill, weight, and outline controls.
  Both text shaders keep the combined weight/outline threshold and its antialiasing
  ramp within the RGB8 distance field's range. Empty atlas texels must stay fully
  transparent, including under minification; otherwise a wide outline fills the
  entire rectangular glyph quad with a translucent background.
- The polar shadow-atlas rasterizer interpolates each edge's light-relative position and measures
  radial distance in the fragment stage. Do not interpolate endpoint distances directly: radial
  length is nonlinear across a projected edge, so doing that overestimates oblique blockers and
  leaks light through long or rotated ShadowCasters.
- `src/rendering/cameras/`: `RenderCamera` (resolved state, see above), `EditorCamera`
  (editor-viewport navigation; pan via `PanByPixels`, zoom-to-cursor via `ZoomAt`).
- `src/rendering/passes/`: ClearPass, GridPass, ScenePass, PickingPass (mouse-pick via id
  buffer), DebugPass — composed by a `RenderPipeline`. A pass may **borrow** shaders/textures
  from `AssetManager` but must never delete them in `Shutdown()` — see the ownership comment on
  `RenderPass`.
  `ScenePass` streams visible tilemap quads for the built-in sprite shader into one vertex
  buffer upload, then draws consecutive texture runs in tile order. It bakes cell placement,
  size, pivot, and atlas UVs into tilemap-local vertices, retaining the tilemap model matrix
  so tangent-space normals rotate and reflect with the map. Sprites and both tile draw paths
  share `Texture2D::BindNormalMap`, which lazily generates and binds each source texture's
  normal map and clears the shader flag for unmapped textures. Custom
  shaders keep the per-tile path because they may depend on local vertex positions or model
  uniforms. Picking remains an on-demand per-tile draw path.
- OpenGL 4.6 core profile.

### Particle simulation

`ParticleManager` owns one growable std430 particle arena shared by every emitter. Each emitter
keeps a persistent slice and a descriptor slot; a parallel owner SSBO maps every arena particle
to that descriptor. `ParticleSimulationPass` collects active emitters, uploads the complete
descriptor table once, then a fused GLSL kernel performs emission and integration across the
arena in one dispatch. Rendering addresses the same arena with base-instance draws, so resizing
or garbage-collecting an emitter only reallocates/reclaims its slice and never copies particles
through the CPU.

All emitters use batched GLSL compute. Legacy scene files may contain `simulationBackend`;
the loader ignores it and subsequent saves omit it. The backend selector and its C++, Python,
and MCP APIs have been removed.

The frame id is a global simulation guard because the Scene and Game view can render the same
world in one engine frame. Play-mode transitions defer arena clearing until a GL context is
current. Emitter slots remain fixed-capacity rings: zeroed particles are dead, emission overwrites
from the per-emitter head, and no readback or atomics are required.

## Frame profiling

The `FrameProfiler` implementation is retained, but the engine does not call
it. Setting `-DROCKENGINE_PROFILING=ON` enables the implementation without
starting collection or producing reports on its own.

## Audio

`src/audio/`: `AudioEngine` (singleton, owns miniaudio's `ma_engine` — the audio device + mixing
graph) and `AudioClip` (a `Resource`, `.audio` meta next to a wav/mp3/ogg/flac source, same
convention as `.texture`/`.font`; see `AssetMetaService`). `AudioEngine` implements the `System`
lifecycle but lives **outside any `Container`**: editor and runtime share one physical device.
`Engine::PostInit()` calls `AudioEngine::Init()` once at startup; `Engine` also drives its updates
and shutdown directly. `AudioSource` (`src/components/AudioSource.cpp`) and `AudioListener` are
Components: an `AudioSource` owns a live `ma_sound*` created lazily against `AudioEngine`'s
engine, runtime-only like `RigidBody`'s `b2BodyId` (never serialized/copied — `Copy()` carries
only the authored fields and leaves it null). `spatialBlend` (0 = always centered/full volume, 1
= fully positional) is implemented by lerping the position fed to miniaudio's spatializer
between the listener's own position and the source's true world position, rather than a
separate fake volume/pan blend — real panning and distance attenuation fall out of miniaudio's
own spatializer at any blend in between. The active listener is resolved once per frame in
`AudioEngine::Update`, after the active world updates, via
`AudioListener::GetMain()`, falling back to `Camera::GetMain()` so positional audio works with
zero setup. `GizmosManager` displays the `audio_source_icon` at active source objects; selected,
enabled sources also get scale-independent min/max distance rings with draggable handles that
emit one `minDistance` or `maxDistance` edit on release for the editor undo bridge. miniaudio is
vendored as `External/miniaudio/miniaudio.h` (single-header, like
stb/glad); `AudioEngine.cpp` is the one translation unit with `MINIAUDIO_IMPLEMENTATION` defined.

**Two Windows gotchas, both already handled — don't undo them:**
- `AudioEngine::Init()` calls `CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)`
  before touching miniaudio. miniaudio's Win32 context init calls `CoInitializeEx` on the
  *calling* thread with `COINIT_MULTITHREADED` and holds that apartment for the context's life.
  Windows OLE drag-and-drop (`RegisterDragDrop` for drop targets, `DoDragDrop` under every
  `QDrag::exec()`) needs the GUI thread **STA**. Whoever touches COM first wins the apartment,
  and if miniaudio wins, Qt's `OleInitialize()` fails with `RPC_E_CHANGED_MODE` and **all editor
  drag-and-drop silently dies** — Folder-view assets, the sprite hover column, Hierarchy rows —
  while everything else keeps working, with no error anywhere. Claiming STA first makes us agree
  with Qt rather than race it, so it does not matter whether Qt initializes OLE eagerly (at
  `QApplication` construction) or lazily (at first drop-target registration). Do **not** "fix"
  this by reordering init instead — the ordering is not knowable from outside Qt.
- `miniaudio.h` drags in `<windows.h>`, whose `CreateEvent` macro rewrites every
  `Observable::CreateEvent()` parsed after it into `CreateEventA` — a link error pointing at
  unrelated static Event initializers. `AudioEngine.cpp` `#undef`s it right after the include.

## Input & gamepads

`CursorManager` is the process-global, window-system-neutral cursor intent: visibility,
`None`/`Confined`/`Locked` capture, sprite id, and pixel hotspot. Like gamepad hardware it is
not attached to a `Container` and is never deep-copied. Engine code and Python mutate only this
state; `GameViewGui` translates it to Qt and `PlayerApp` translates it to SDL. Exiting play mode
resets it so a stopped script cannot leave the editor pointer hidden or captured. Locked input
uses `InputManager`'s per-frame mouse delta; absolute position remains centered.

Keyboard/mouse and gamepads reach the engine by **opposite routes**, and the difference drives
most of the design here.

- **Keyboard/mouse is pushed in.** Engine has no windows, so `SceneViewGui`/`GameViewGui`
  forward Qt events into `InputManager::SetKeyState` / `SetMouseButtonState` /
  `SetMousePosition` (raw `Qt::Key` / `Qt::MouseButton` ints — there is no engine-side keycode
  enum). Input therefore only flows while a viewport has Qt focus.
- **Gamepads are polled.** `GamepadService` (`src/input/GamepadService.cpp`, singleton) asks the
  OS directly once per frame. No Qt, no focus, no events.

**`GamepadService` lives outside any `Container`**, alongside `Renderer`/`AssetManager`/
`AudioEngine` and for the identical reason: a controller is hardware, and hardware has no
per-world identity. There is one DualSense on the desk whether the editor or runtime container
is ticking, and deep-copying it into play mode would mean two objects fighting over one device
handle. `InputManager` (which *is* a per-Container `System`) reads the service each frame and
derives the pressed/released **edges**, so scripts still get container-scoped input off one
shared device — the same split as `AudioEngine` (global device) vs `AudioSource` (per-world
component).

**SDL3 is the backend**, vendored as `External/SDL`. `SDL_VIDEO` **used to be OFF**, and the
comment block in `External/CMakeLists.txt` used to call that the whole point: the video code was
never compiled, so SDL *could not* create a window even by accident. **That is no longer true** —
`RockEnginePlayer` (see `Player/CLAUDE.md`) needs exactly that capability, so video and OpenGL
are compiled in. The invariant survives as a rule rather than an impossibility:

> Only `RockEnginePlayer` calls `SDL_INIT_VIDEO`. The editor process calls `SDL_INIT_GAMEPAD`
> and nothing else, and Qt still owns every window in the editor.

If `SDL_INIT_VIDEO` or `SDL_CreateWindow` ever becomes reachable from `Editor/` or
`RockEngineLauncher`, that rule is broken and two window systems are fighting over one process.
`SDL_GPU`/`RENDER`/`CAMERA` are pinned **off** explicitly — they are `cmake_dependent_option`s on
`SDL_VIDEO` and would otherwise switch themselves on now; we render through glad against GL 4.6.
`SDL_AUDIO` is off too — miniaudio owns audio. `HIDAPI`/`SENSOR`/`POWER`/`HAPTIC` stay **on**, and
that is what supplies the PlayStation feature set (gyro, accelerometer, touchpad fingers,
lightbar, battery); turn any of them off and a DualSense silently degrades to a generic pad. Qt6
dropped QtGamepad and Engine must not depend on Qt anyway, which is why an external library was
needed at all.

Details worth knowing before changing any of it:

- **Poll order is a correctness constraint.** `GamepadService::Update()` runs in
  `Engine::Update()` **before** `activeContainer->Update()`, because `InputManager::Update()`
  derives this frame's edges from it. Polling after the container tick puts a one-frame lag on
  every controller input.
- **`GamepadTypes.hpp` includes no SDL header.** SDL is an implementation detail of
  `GamepadService.cpp`; letting `SDL_gamepad.h` leak into engine headers would drag it into
  every binding and script-facing TU. `GamepadService.hpp` stores pads as `void*` for the same
  reason.
- **`GamepadButton`/`GamepadAxis` mirror SDL's enum ordering** so translation is a cast, not a
  switch. `GamepadService.cpp` `static_assert`s that correspondence — an SDL upgrade that
  reorders its enum breaks the build there instead of silently swapping Circle for Cross.
- **Buttons are named by position** (`South`/`East`/`West`/`North`), the only naming that stays
  true across vendors. `gamepad_system.py` adds `CROSS`/`CIRCLE`/`SQUARE`/`TRIANGLE` and
  `A`/`B`/`X`/`Y` aliases so script code reads naturally without the engine picking a side.
- **Stick Y is flipped once, in `ReadPad`.** SDL reports Y-down; a Y-up 2D engine wants "push
  up, get +1". Touchpad Y is flipped to match.
- **Deadzone is radial and lives in `InputManager`**, not the service — the service reports raw
  hardware. Per-axis deadzoning is deliberately avoided (it makes diagonals reach further than
  cardinals).
- **Focus gating.** A polled pad has no focus concept, so without this a game left in play mode
  keeps responding while you work in another app. `Editor::Init` connects Qt's
  `applicationStateChanged` to `GamepadService::SetApplicationFocused`. While unfocused every
  `GetState()` returns zeroes and rumble is cut, but devices stay open so nothing is
  re-enumerated on the way back. `IsConnected()` still answers honestly — "is a pad plugged in"
  is not input, and a controller icon in the UI should not flicker when you alt-tab.
- **Rumble outlives its owner.** The motors latch in the controller's own hardware, so anything
  that ends a session has to zero them: `ExitPlayMode`, `Engine::Shutdown`, focus loss, and
  `GamepadService::Shutdown` all do. A script cannot leave a pad buzzing on the desk.
- **COM apartment.** `GamepadService::Init()` claims `COINIT_APARTMENTTHREADED`
  before `SDL_Init`, exactly as `AudioEngine` does and for the same drag-and-drop reason (see
  the Audio section above). Both claim STA defensively, so the ordering between audio, gamepads
  and Qt startup does not matter. Don't "fix" it by reordering init.
- **`InputManager::Copy()` seeds pad buttons from live hardware** into both the current and
  previous buffers, so entering play mode while holding a button reads as *down* but never fires
  a phantom *press* edge on the runtime container's first frame.
- **Steam Input** hides the physical pad behind a virtual one when a game runs under Steam. SDL
  handles that correctly; `GamepadState::steamHandle` is non-zero when it is in play, which is
  the signal that remapping is Steam's job and the game should not offer its own.

## Scripting — C++ side (pybind11)

- `PYBIND11_EMBEDDED_MODULE(rock_engine, ...)` in `src/bindings/PythonBindings.cpp` exposes
  submodules `core`, `systems`, `components`, `rendering`, `audio`. Each `Bind*` function lives
  in its own file under `src/bindings/`.
- The embedded interpreter is started in `Engine::Init` (`scoped_interpreter` +
  `gil_scoped_release`).
- Adding a new C++ type to scripting: write a `Bind<Type>` in a bindings file, declare + call
  it in `PythonBindings.cpp`, then add the matching Python handler under `Domain/lib/api/`
  (keep the two in sync).

## When changing Engine code

- New serializable type → register with `SerializableFactory` / the component registrars,
  implement `Serialize`/`Deserialize`, give it a `GetTypeName()`.
- Anything that must survive play mode → make it copyable via `Copy()` (play mode deep-copies
  the editor container).
- Decoupled notifications → use the Observable/Event pattern, not direct coupling.
- Singletons expose a static `Get()`.
