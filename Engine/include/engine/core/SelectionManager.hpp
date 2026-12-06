#pragma once
#include "engine/core/System.hpp"
#include "engine/serialization/Serializable.hpp"
#include <string>
#include <unordered_map>
#include <vector>

class GameObject;

class SelectionManager : public System {
public:
    static inline const Event SELECTION_CHANGED_EVENT = Observable::CreateEvent();

    SelectionManager() = default;
    ~SelectionManager() override = default;

    void Init() override;
    void Shutdown() override;

    SelectionManager* Copy() override;
    SelectionManager* Copy(Container* container) override;

    void Select(const std::string& objectId);                
    void SelectMany(const std::vector<std::string>& ids);   
    void AddToSelection(const std::string& objectId);
    void RemoveFromSelection(const std::string& objectId);
    void ToggleSelection(const std::string& objectId);
    void ClearSelection();
    void Deselect() { ClearSelection(); }                 

    const std::vector<std::string>& GetSelectedIds() const { return m_selectedIds; }
    const std::string& GetPrimaryId() const;
    bool IsSelected(const std::string& objectId) const;
    std::size_t GetSelectionCount() const { return m_selectedIds.size(); }
    std::vector<std::string> GetSelectedRoots() const;

    const std::string& GetSelectedId() const { return GetPrimaryId(); }
    bool HasSelection() const { return !m_selectedIds.empty(); }
    Serializable* GetSerializable() const;                      
    Serializable* GetSerializable(const std::string& id) const;   

private:
   
    void SetSelection(std::vector<std::string> ids);
    bool Resolves(const std::string& id) const;
    void ClearShutdownSubs();

    Registry* registry = nullptr;
    int m_assetRemovedSub = -1;
    std::vector<std::string> m_selectedIds;              
    std::unordered_map<std::string, int> m_shutdownSubs;  
};
