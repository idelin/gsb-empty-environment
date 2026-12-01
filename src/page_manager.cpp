#include "aries/page_manager.hpp"

namespace aries {

PageManager::PageManager(PageFile& file, CrashController* crash)
    : file_(file), crash_(crash) {}

CachedPage& PageManager::get(PageId page_id) {
    auto it = cache_.find(page_id);
    if (it != cache_.end()) {
        return *it->second;
    }

    auto cached = std::make_unique<CachedPage>();
    cached->id = page_id;
    if (auto image = file_.tryRead(page_id)) {
        cached->page = SlottedPage::fromBytes(*image);
        cached->exists_on_disk = cached->page.hasValidMagic();
        if (!cached->exists_on_disk) {
            cached->page = SlottedPage::empty(page_id);
        }
    } else {
        cached->page = SlottedPage::empty(page_id);
        cached->exists_on_disk = false;
    }
    CachedPage* raw = cached.get();
    cache_.emplace(page_id, std::move(cached));
    return *raw;
}

PageId PageManager::allocatePage() {
    const uint64_t count = file_.pageCount();
    if (count > static_cast<uint64_t>(kInvalidPageId)) {
        throw AriesError("page id space exhausted");
    }
    const PageId page_id = static_cast<PageId>(count);
    CachedPage cached;
    cached.id = page_id;
    cached.page = SlottedPage::empty(page_id);
    cached.exists_on_disk = true;
    file_.write(page_id, cached.page.bytes());

    auto owned = std::make_unique<CachedPage>();
    owned->id = page_id;
    owned->page = std::move(cached.page);
    owned->exists_on_disk = true;
    cache_.emplace(page_id, std::move(owned));
    return page_id;
}

void PageManager::flush(CachedPage& cached) {
    file_.write(cached.id, cached.page.bytes());
    cached.dirty = false;
    cached.rec_lsn = 0;
    cached.exists_on_disk = true;
    if (crash_ != nullptr) {
        crash_->emit(CrashEvent{CrashPoint::PageFlushed, 0,
                                cached.page.pageLsn(), LogType::Update,
                                cached.id});
    }
}

void PageManager::flushAllDirty() {
    for (auto& [id, cached] : cache_) {
        (void)id;
        if (cached->dirty) {
            flush(*cached);
        }
    }
}

void PageManager::markDirty(PageId page_id, Lsn lsn) {
    CachedPage& cached = get(page_id);
    if (!cached.dirty) {
        cached.dirty = true;
        cached.rec_lsn = lsn;
    } else if (lsn < cached.rec_lsn) {
        cached.rec_lsn = lsn;
    }
}

std::vector<PageId> PageManager::dirtyPageIds() const {
    std::vector<PageId> result;
    for (const auto& [id, cached] : cache_) {
        if (cached->dirty) {
            result.push_back(id);
        }
    }
    return result;
}

Lsn PageManager::recLsn(PageId page_id) const {
    auto it = cache_.find(page_id);
    if (it == cache_.end()) {
        return kInvalidLsn;
    }
    return it->second->rec_lsn;
}

bool PageManager::existsOnDisk(PageId page_id) const {
    auto it = cache_.find(page_id);
    if (it != cache_.end()) {
        return it->second->exists_on_disk;
    }
    return file_.exists(page_id);
}

}  // namespace aries
