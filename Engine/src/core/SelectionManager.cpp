#include "engine/core/SelectionManager.hpp"
#include <algorithm>
#include "engine/core/Container.hpp"
#include "engine/core/GameObject.hpp"
#include "engine/core/HierarchyUtils.hpp"
#include "engine/core/RuntimeObject.hpp"
#include "engine/serialization/Registry.hpp"
#include "engine/rendering/core/AssetManager.hpp"

namespace {
const std::string kEmptyId;
}

void SelectionManager::Init()
{
    registry = container->FindSystem<Registry>();
    m_selectedIds.clear();
    m_shutdownSubs.clear();
    m_assetRemovedSub = AssetManager::Get().Subscribe([this](std::any data) {
        RemoveFromSelection(std::any_cast<const std::string&>(data));
        return true;
    }, AssetManager::ASSET_REMOVED_EVENT);
}

void SelectionManager::Shutdown()
{
    if (m_assetRemovedSub >= 0) {
        AssetManager::Get().Unsubscribe(m_assetRemovedSub);
        m_assetRemovedSub = -1;
    }
    m_shutdownSubs.clear();
    m_selectedIds.clear();
}

SelectionManager* SelectionManager::Copy()
{
    return new SelectionManager();
}

SelectionManager* SelectionManager::Copy(Container* container)
{
    auto* copy = new SelectionManager();
    copy->Attach(container);
    return copy;
}

bool SelectionManager::Resolves(const std::string& id) const
{
    if (id.empty()) return false;
    if (registry && registry->Find<Serializable>(id)) return true;

    auto& assets = AssetManager::Get();
    return assets.GetSprite(id) || assets.GetMaterial(id)
        || assets.GetTexture(id) || assets.GetShader(id)
        || assets.GetFont(id) || assets.GetAudioClip(id)
        || assets.GetTileMap(id) || assets.GetTileSet(id);
}

void SelectionManager::ClearShutdownSubs()
{
    for (const auto& [id, subId] : m_shutdownSubs) {
        if (!registry) break;
        if (auto* obj = registry->Find<RuntimeObject>(id)) obj->Unsubscribe(subId);
    }
    m_shutdownSubs.clear();
}

void SelectionManager::SetSelection(std::vector<std::string> ids)
{
    std::vector<std::string> next;
    next.reserve(ids.size());
    for (auto& id : ids) {
        if (!Resolves(id)) continue;
        if (std::find(next.begin(), next.end(), id) != next.end()) continue;
        next.push_back(std::move(id));
    }
    if (next == m_selectedIds) return;

    ClearShutdownSubs();
    m_selectedIds = std::move(next);

    for (const std::string& id : m_selectedIds) {
        if (!registry) break;
        auto* obj = registry->Find<RuntimeObject>(id);
        if (!obj) continue;   

        m_shutdownSubs[id] = obj->Subscribe([this, id](std::any) {
            m_shutdownSubs.erase(id);
            RemoveFromSelection(id);
            return false;
        }, RuntimeObject::SHUTDOWN_EVENT);
    }

    Notify(SELECTION_CHANGED_EVENT,
           m_selectedIds.empty() ? std::string{} : m_selectedIds.back());
}

void SelectionManager::Select(const std::string& objectId)
{
    if (m_selectedIds.size() == 1 && m_selectedIds[0] == objectId) return;
    SetSelection({objectId});
}

void SelectionManager::SelectMany(const std::vector<std::string>& ids)
{
    SetSelection(ids);
}

void SelectionManager::AddToSelection(const std::string& objectId)
{
    if (IsSelected(objectId)) return;
    std::vector<std::string> next = m_selectedIds;
    next.push_back(objectId);       
    SetSelection(std::move(next));
}

void SelectionManager::RemoveFromSelection(const std::string& objectId)
{
    if (!IsSelected(objectId)) return;
    std::vector<std::string> next;
    next.reserve(m_selectedIds.size());
    for (const std::string& id : m_selectedIds)
        if (id != objectId) next.push_back(id);
    SetSelection(std::move(next));
}

void SelectionManager::ToggleSelection(const std::string& objectId)
{
    if (IsSelected(objectId)) RemoveFromSelection(objectId);
    else                      AddToSelection(objectId);
}

void SelectionManager::ClearSelection()
{
    SetSelection({});
}

const std::string& SelectionManager::GetPrimaryId() const
{
    return m_selectedIds.empty() ? kEmptyId : m_selectedIds.back();
}

bool SelectionManager::IsSelected(const std::string& objectId) const
{
    return std::find(m_selectedIds.begin(), m_selectedIds.end(), objectId)
        != m_selectedIds.end();
}

std::vector<std::string> SelectionManager::GetSelectedRoots() const
{
    return HierarchyUtils::FilterToRoots(container, m_selectedIds);
}

Serializable* SelectionManager::GetSerializable() const
{
    return GetSerializable(GetPrimaryId());
}

Serializable* SelectionManager::GetSerializable(const std::string& id) const
{
    if (id.empty()) return nullptr;

    if (auto* reg = container ? container->FindSystem<Registry>() : nullptr) {
        if (auto* obj = reg->Find<Serializable>(id)) return obj;
    }

    auto& assets = AssetManager::Get();
    if (auto* s  = assets.GetSprite(id))   return s;
    if (auto* m  = assets.GetMaterial(id)) return m;
    if (auto* t  = assets.GetTexture(id))  return t;
    if (auto* sh = assets.GetShader(id))   return sh;
    if (auto* f  = assets.GetFont(id))     return f;
    if (auto* a  = assets.GetAudioClip(id)) return a;
    if (auto* tm = assets.GetTileMap(id))  return tm;
    if (auto* ts = assets.GetTileSet(id))  return ts;

    return nullptr;
}
