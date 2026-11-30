#include <QSpinBox>
#include <QToolButton>
#include "utils/AssetPickerWidget.hpp"
#include <gtest/gtest.h>

#include "EditorSceneFixture.hpp"
#include "dock-widgets/SceneToolbars.hpp"
#include "engine/components/TileMapEditor.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/rendering/core/AssetManager.hpp"
#include "engine/tilemap/TileSet.hpp"
#include "utils/TilePaintState.hpp"

class TilePaletteTest : public EditorSceneTest {};

TEST_F(TilePaletteTest, ShowsNoneAndIntegerPaintSize) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* editor = new TileMapEditor();
    object->AddComponent(editor);

    SceneTilePalette palette(nullptr);
    palette.SetEditor(editor->GetID());
    auto* button = palette.findChild<QToolButton*>("SceneTilePickerButton");
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), "None");
    EXPECT_FALSE(button->icon().isNull());
    auto* size = palette.findChild<QSpinBox*>("SceneTileBrushSize");
    ASSERT_NE(size, nullptr);
    EXPECT_EQ(size->minimum(), 1);
    EXPECT_EQ(size->maximum(), 16);
    const int originalSize = size->value();
    size->setValue(16);
    EXPECT_EQ(TilePaintState::Get().brushSize, 16);
    size->setValue(originalSize);
    EXPECT_EQ(TilePaintState::Get().componentId, editor->GetID());
    EXPECT_EQ(TilePaintState::Get().selectedTileId, EMPTY_TILE_ID);

    palette.SetEditor({});
    EXPECT_TRUE(TilePaintState::Get().componentId.empty());
}

TEST_F(TilePaletteTest, SelectingTileChangesPaintAndPreviewAndNoneErases) {
    auto* object = new GameObject();
    scene->AddGameObject(object);
    auto* editor = new TileMapEditor();
    object->AddComponent(editor);

    auto* tileSet = new TileSet();
    Tile tile;
    tile.name = "Grass";
    tileSet->SetTile(7, tile);
    const std::string tileSetId = tileSet->GetID();
    AssetManager::Get().AddTileSet(tileSet);
    struct RemoveTileSet {
        std::string id;
        ~RemoveTileSet() { AssetManager::Get().RemoveAsset(id); }
    } cleanup{tileSetId};
    editor->SetTileSet(tileSet);

    SceneTilePalette palette(nullptr);
    palette.SetEditor(editor->GetID());
    auto* button = palette.findChild<QToolButton*>("SceneTilePickerButton");
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->text(), "Grass");
    EXPECT_EQ(TilePaintState::Get().selectedTileId, 7u);

    button->click();
    auto* picker = button->findChild<AssetPickerWidget*>();
    ASSERT_NE(picker, nullptr);
    auto* tiles = picker->findChild<QListWidget*>("AssetPickerList");
    ASSERT_NE(tiles, nullptr);
    ASSERT_EQ(tiles->count(), 2);
    picker->onSelected(std::to_string(EMPTY_TILE_ID));
    EXPECT_EQ(TilePaintState::Get().selectedTileId, EMPTY_TILE_ID);
    EXPECT_EQ(button->text(), "None");
    EXPECT_FALSE(button->icon().isNull());
    picker->onSelected("7");
    EXPECT_EQ(TilePaintState::Get().selectedTileId, 7u);
    EXPECT_EQ(button->text(), "Grass");
    picker->close();

    palette.SetEditor({});
    editor->SetTileSet(nullptr);
}
