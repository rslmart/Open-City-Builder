// The driver's texture table (nSGLDX7::cTextureManager's observable behaviour, minus all D3D7 surface plumbing):
// handle allocation and reuse, validity, per-texture sampler parameters, alpha-bit queries and the pixel-format conversion
// of LoadTextureLevel. Storage is behind ITextureBackend (Metal in the shipping build, a recorder in tests).
//
// Observable rules reproduced:
//  * Init creates texture 0, a 1x1 opaque-white ARGB8888 texture, so the first NewTexture() after Init returns 1.
//  * NewTexture() reuses the most recently freed handle first (LIFO), else appends; the new entry is valid but has no surface.
//  * Create fails (returns false, handle stays allocated) for an invalid handle or a size with (w-1)|(h-1) > 0xfff.
//  * LoadTextureLevel fails for an invalid handle / no surface / level >= mip count (level 0 always allowed) / unsupported
//    (format, type) pair / source-destination pair without a converter. A compressed destination only accepts x=y=0 and
//    silently skips the copy otherwise (still reports success, as the original does).
//  * Sampler parameters (types 0..3: mag, min, wrap S, wrap T) default to (0, 0, 3, 3).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <vector>

#include "platform/WaitProbe.h"

namespace gd {

// eGDInternalTextureFormat
enum InternalFormat : std::uint32_t { kFmtRGB565 = 0, kFmtRGB888 = 1, kFmtARGB4444 = 2, kFmtARGB1555 = 3, kFmtARGB8888 = 4, kFmtDXT1 = 5, kFmtDXT3 = 6, kFmtDXT5 = 7 };

class ITextureBackend {
public:
    virtual ~ITextureBackend() = default;
    virtual bool CreateSurface(std::uint32_t id, std::uint32_t format, std::uint32_t width, std::uint32_t height, std::uint32_t mipLevels) = 0;
    virtual void DestroySurface(std::uint32_t id) = 0;
    // Pixels are BGRA8 rows (tight, width*4 bytes) for uncompressed formats, or the level's raw S3TC blocks.
    virtual bool UploadLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t width,
                             std::uint32_t height, const std::uint8_t* data, bool compressed) = 0;
};

struct TextureParams {   // cTextureInfo
    std::uint32_t magFilter = 0, minFilter = 0, wrapS = 3, wrapT = 3;
};

// A call that reaches the backend may be given the lock that guards the table: it is let go while the backend works (and the pixels
// are converted) and held again when the result is stored, so another thread sees the texture as it was before the call or after it.
// Only one thread makes these calls; meanwhile others may take handles and ask.
class cTextureTable {
public:
    using Mutex = platform::CountedMutex<std::mutex, platform::CountedLockId::Textures>;   // a lock that is taken again after the work counts too
    using Lock = std::unique_lock<Mutex>;
    explicit cTextureTable(ITextureBackend* backend) : backend_(backend) {}

    void Init();                                                        // CreateDefaultTextures
    std::uint32_t NewTexture();                                         // @ 0x10060bbc4
    void FreeTexture(std::uint32_t id, Lock* lock = nullptr);           // @ 0x10060b452
    bool IsValid(std::uint32_t id) const;                               // @ 0x10060b756
    bool HasTexture(std::uint32_t id) const;                            // @ 0x10060ba5a (valid and has a surface)
    bool HasAlpha(std::uint32_t id) const;                              // @ 0x10060bd20 (a format past RGB565 and RGB888)
    bool CreateTexture(std::uint32_t id, std::uint32_t hint, std::uint32_t format, std::uint32_t width, std::uint32_t height,
                       std::uint32_t mipLevels, Lock* lock = nullptr);  // @ 0x10060b5bc
    bool LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t width,
                          std::uint32_t height, std::uint32_t gdFormat, std::uint32_t gdType, std::uint32_t rowLengthPixels,
                          const void* pixels, Lock* lock = nullptr);    // @ 0x10060b8aa
    bool SetTextureParam(std::uint32_t id, std::uint32_t type, std::uint32_t value);   // @ 0x10060be44
    bool GetTextureParams(std::uint32_t id, TextureParams& out) const;  // @ 0x10060bedc
    std::uint32_t Size() const { return static_cast<std::uint32_t>(entries_.size()); }
    // The check that nothing draws with a freed handle (thread-check builds, SC4_SCENECHECK=1): a freed one is not given out again, and
    // drivers that ask for its alpha, as they do at each bind, are reported.
    static inline bool checkFreed =
#if defined(OCB_THREADCHECK)
        true;
#else
        std::getenv("SC4_SCENECHECK") != nullptr;
#endif
    static inline unsigned freedBinds = 0;
    std::uint32_t FormatOf(std::uint32_t id) const { return id < entries_.size() ? entries_[id].format : 0; }
    // the size of a level of a created texture (0 x 0 when there is none)
    void LevelSize(std::uint32_t id, std::uint32_t level, std::uint32_t& width, std::uint32_t& height) const;

private:
    struct Entry {
        bool valid = false;
        bool hasSurface = false;
        std::uint32_t hint = 0, width = 0, height = 0, mipLevels = 0, format = 0;
        TextureParams params;
    };
    std::vector<Entry> entries_;
    std::vector<std::uint32_t> freeList_;
    ITextureBackend* backend_;
};

// The table reached from two threads (built-in mod "simthread", platform/CityLock.h). The simulation thread's tick takes a
// handle at once but queues its create, load and delete, each load with its own copy of the pixels; the main thread runs the
// queue each time it takes the city lock, before and after, so the backend sees the operations in the order the lock changed hands. The
// main thread's own calls run at once. A queued delete keeps its handle allocated until it runs, so the handle is not handed
// out again while work for it is still queued or under way. One mutex guards the handles and the queue (not taken while no
// simulation thread exists); it is held for bookkeeping only, never while the backend works or pixels are copied or converted, so
// neither thread waits for the other's work. What a caller of a queued call can see: its failure is known only when the queue runs,
// and HasTexture stays false until its create has run.
class cTextureQueue {
public:
    explicit cTextureQueue(cTextureTable& table) : table_(table) {}
    std::uint32_t NewTexture();
    bool IsValid(std::uint32_t id) const;
    void FreeTexture(std::uint32_t id, bool queue);
    bool CreateTexture(std::uint32_t id, std::uint32_t hint, std::uint32_t format, std::uint32_t width, std::uint32_t height,
                       std::uint32_t mipLevels, bool queue);
    bool LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t width,
                          std::uint32_t height, std::uint32_t gdFormat, std::uint32_t gdType, std::uint32_t rowLengthPixels,
                          const void* pixels, bool queue);
    // The main thread, with or without the city lock: the queued operations in order; how many failed. An operation that runs at
    // once runs them first, so the order is always the callers' order. What is queued while a run is under way waits for the next one
    // (the main thread never chases the simulation). Lock order: the city, then this table's mutex.
    std::uint32_t Run();
    // The table's values the drawing reads and sets.
    bool Params(std::uint32_t id, TextureParams& out);   // of texture 0 where there is no such one
    bool HasTexture(std::uint32_t id) const;
    bool HasAlpha(std::uint32_t id) const;
    bool SetParam(std::uint32_t id, std::uint32_t param, std::uint32_t value);
    bool Empty() const;   // nothing waits for the next run
    std::uint64_t Freed() const { return freed_; }   // main thread: the textures that are gone, so far
    static constexpr unsigned kDeletesPerPicture = 32;   // while one is kept: what more there is waits for later ones
    static inline std::atomic<double> longestDeletes = 0.0;   // written by the main thread: ms that the deletes that had waited took in one run, for the perf log

private:
    struct Command {
        enum Kind : std::uint8_t { kCreate, kLoad, kFree } kind = kFree;
        std::uint32_t id = 0, hint = 0, format = 0, level = 0, x = 0, y = 0, width = 0, height = 0, mips = 0, gdFormat = 0, gdType = 0;
        bool compressed = false;
        std::uint64_t picture = 0;   // kFree: the last one begun when it was asked for
        std::vector<std::uint8_t> pixels;
    };
    std::uint32_t RunQueued();
    void Delete(std::uint32_t id, std::uint64_t picture, cTextureTable::Lock& lock);
    cTextureTable::Lock Lock() const;   // the mutex, or nothing without a simulation thread
    cTextureTable& table_;
    friend struct platform::CountedLocksTest;
    mutable cTextureTable::Mutex mutex_;
    std::vector<Command> queue_;
    std::vector<Command> running_;   // the run under way (main thread only); empty between runs, keeps its storage
    struct Waiting { std::uint32_t id; std::uint64_t picture; };
    std::vector<Waiting> freeLater_;   // main thread only: deletes that a run after this one makes (Delete)
    std::uint64_t freed_ = 0;          // main thread only
    std::uint64_t deletesAt_ = 0;      // main thread only: the picture that was kept at the last delete, and the deletes since it was taken
    unsigned deletes_ = 0;
};

// Decodes `pixels` (a source format of nSGLDX7::eSupportedSourceFormat) into BGRA8 at the precision of `internalFormat`
// (the original converts source -> destination format with nsTexelOp, then the GPU expands). Returns false when there is no
// converter for the pair. `rowBytes` is the source row pitch.
bool ConvertToBGRA8(std::uint32_t sourceFormat, std::uint32_t internalFormat, const void* pixels, int rowBytes, int width,
                    int height, std::vector<std::uint8_t>& bgra);

}  // namespace gd
