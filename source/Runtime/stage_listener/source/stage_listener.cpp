#include "stage_listener/stage_listener.h"

RUZINO_NAMESPACE_OPEN_SCOPE

StageListener::StageListener(const pxr::UsdStagePtr& stage) : stage_(stage)
{
    if (!stage_)
        throw std::runtime_error("Invalid stage pointer");
    for (const auto& prim : stage_->Traverse())
        previousPrimPaths_.insert(prim.GetPath());
    objectsChangedKey_ = pxr::TfNotice::Register(
        pxr::TfCreateWeakPtr(this), &StageListener::OnObjectsChanged, stage_);
}

StageListener::~StageListener()
{
    pxr::TfNotice::Revoke(objectsChangedKey_);
}

void StageListener::GetDirtyPaths(DirtyPathSet& outDirtyPaths)
{
    std::lock_guard lock(mutex_);
    outDirtyPaths = std::move(dirtyPaths_);
    dirtyPaths_.clear();
}

void StageListener::OnObjectsChanged(
    const pxr::UsdNotice::ObjectsChanged& notice)
{
    if (!stage_)
        return;

    // A property resync (create/remove/retype) only affects its owner.
    // Structural resyncs invalidate the entire indicated subtree. SdfPath
    // ordering groups descendants, so unrelated prims are never scanned.
    std::set<pxr::SdfPath> added, removed, changed;
    {
        std::lock_guard lock(mutex_);
        for (const auto& path : notice.GetChangedInfoOnlyPaths()) {
            if (!path.IsAbsoluteRootPath())
                changed.insert(path.GetPrimPath());
        }
        for (const auto& path : notice.GetResyncedPaths()) {
            if (path.IsPropertyPath()) {
                changed.insert(path.GetPrimPath());
                continue;
            }
            if (!path.IsAbsoluteRootOrPrimPath())
                continue;
            auto it = previousPrimPaths_.lower_bound(path);
            while (it != previousPrimPaths_.end() && it->HasPrefix(path)) {
                removed.insert(*it);
                it = previousPrimPaths_.erase(it);
            }
            auto root = stage_->GetPrimAtPath(path);
            if (!root)
                continue;
            for (const auto& prim : pxr::UsdPrimRange(root)) {
                auto current = prim.GetPath();
                if (current.IsAbsoluteRootPath())
                    continue;
                previousPrimPaths_.insert(current);
                if (removed.erase(current))
                    changed.insert(current);
                else
                    added.insert(current);
            }
        }
        dirtyPaths_.insert(added.begin(), added.end());
        dirtyPaths_.insert(removed.begin(), removed.end());
        dirtyPaths_.insert(changed.begin(), changed.end());
    }

    // Do not call application code while holding the dirty-path lock.
    if (prim_removed_callback_)
        for (const auto& path : removed)
            prim_removed_callback_(path);
    if (prim_added_callback_)
        for (const auto& path : added)
            if (auto prim = stage_->GetPrimAtPath(path))
                prim_added_callback_(prim);
    if (prim_changed_callback_)
        for (const auto& path : changed)
            if (!added.count(path) && !removed.count(path))
                prim_changed_callback_(path);
}

RUZINO_NAMESPACE_CLOSE_SCOPE
