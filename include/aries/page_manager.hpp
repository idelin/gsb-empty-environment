#pragma once

#include "aries/crash.hpp"
#include "aries/page_file.hpp"
#include "aries/slot_page.hpp"

#include <memory>
#include <unordered_map>
#include <vector>

namespace aries {

// A cached page with buffer-manager metadata.
struct CachedPage {
    PageId id;
    SlottedPage page;
    bool exists_on_disk = false;  // The page had a durable image at load.
    bool dirty = false;
    Lsn rec_lsn = 0;  // Oldest LSN that made this page dirty (DPT RecLSN).
};

// Write-through page cache backed by PageFile. Every flush is a full-page
// durable write; the WAL has already been made durable by the caller before
// any page flush (WAL protocol).
class PageManager {
public:
    PageManager(PageFile& file, CrashController* crash);

    // Returns the cached page, loading the durable image or formatting a new
    // blank page when the id does not exist yet.
    CachedPage& get(PageId page_id);

    // Allocates the next contiguous page id and durably writes an empty page.
    PageId allocatePage();

    void flush(CachedPage& cached);
    void flushAllDirty();

    void markDirty(PageId page_id, Lsn lsn);
    std::vector<PageId> dirtyPageIds() const;
    Lsn recLsn(PageId page_id) const;

    bool existsOnDisk(PageId page_id) const;
    const std::unordered_map<PageId, std::unique_ptr<CachedPage>>& cache()
        const {
        return cache_;
    }

private:
    PageFile& file_;
    CrashController* crash_;
    std::unordered_map<PageId, std::unique_ptr<CachedPage>> cache_;
};

}  // namespace aries
