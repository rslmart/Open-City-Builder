// The packed form of a save's object lists (type group 0x299b2d1b, sc4/DBSegment.h): the port's own format.
// A plain list is a row of objects {u32 size, u32 checksum, body: u32 id and the rest}; the size counts all of it, the checksum is
// nRZHash::CRC32 of the first 250,000 bytes of the body. Packed, all numbers little-endian:
//   block...        whole objects, together at most kBlockSize plain bytes, or one piece of an object larger than that
//   block header... every block's header once more, in order: the index
//   end             u32 kListMagic, u32 number of blocks, u32 crc32 of the index and these two numbers
// A block is its PackedBlockHeader and `stored` bytes, which its packer (1: a zlib stream) turns into the contents:
//   kObjects        the sizes of the objects, all first bytes, all second bytes and so on; then for each size, in the order the
//                   sizes first appear, the first body byte of all objects of that size, the second byte of all, and so on
//   kFirstPiece     the first kBlockSize bytes of a large object, as they are; pieces of kBlockSize follow, the last may be shorter
//   kNextPiece      the object goes on
// The checksums of whole objects are left out and made again. Nothing is shared between blocks: any thread packs or unpacks any one.
// An empty list is only the end. Another layout needs another kListMagic and kBlockMagic. No list begins like a compressed record (0x10 0xfb at byte 4), nor with a size that fits an object.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "jobs/InOrder.h"

struct PackedBlockHeader {
    enum Kind : std::uint16_t { kObjects = 0, kFirstPiece = 1, kNextPiece = 2 };
    std::uint32_t magic;     // kBlockMagic
    std::uint16_t packer;    // kZlib
    std::uint16_t kind;
    std::uint32_t number;    // its place in the list, from 0
    std::uint32_t objects;   // that begin here: a first piece 1, a next piece 0
    std::uint32_t plain;     // bytes of the plain list it stands for
    std::uint32_t stored;
    std::uint32_t check;     // crc32 of the fields above and the stored bytes

    static constexpr std::uint32_t kBlockMagic = 0x4c424f4fu, kListMagic = 0x454c4f4fu;   // "OOBL", "OOLE"
    static constexpr std::uint16_t kZlib = 1;
    static constexpr std::uint32_t kBlockSize = 4000000;
};
static_assert(sizeof(PackedBlockHeader) == 28);

// Packing, object by object: ObjectBlocks -> PackBlock (any thread) -> the blocks written in order and named to a PackedListIndex.
struct PlainBlock {
    std::uint16_t kind = PackedBlockHeader::kObjects;
    std::uint32_t number = 0;
    std::vector<std::uint32_t> sizes;   // of the objects that begin here
    std::vector<std::uint8_t> bytes;    // the plain list's; the checksums of whole objects are not set
};

class ObjectBlocks {
public:
    using Sink = std::function<bool(PlainBlock&&)>;   // gets each block when it is full
    explicit ObjectBlocks(Sink sink) : sink_(std::move(sink)) {}
    // The next object, given by its body; size and checksum are made here. False: the sink failed, or (nothing is added) the body has
    // no id or the list would pass 4 GB. After a failed sink the list is lost: its block is gone, so do not go on with it.
    bool Add(const std::uint8_t* body, std::size_t length);
    bool Finish() { return open_.bytes.empty() || Send(); }   // hands out the last block

private:
    bool Send();
    Sink sink_;
    PlainBlock open_;
    std::uint32_t blocks_ = 0;
    std::uint64_t total_ = 0;
};

std::vector<std::uint8_t> PackBlock(const PlainBlock& block);   // header and stored bytes; empty: the packer failed

class PackedListIndex {
public:
    void Add(const std::vector<std::uint8_t>& packedBlock);
    std::vector<std::uint8_t> Finish();   // what follows the last block

private:
    std::vector<std::uint8_t> bytes_;
};

class PackedListWriter;

// Packs the blocks of a save's lists, on helpers of the worker pool while the lists' thread goes on. They reach their lists in the order in
// which they came, so the number of helpers changes no byte. When it goes, no helper has anything of the save any more.
class BlockPacker {
public:
    static constexpr std::size_t kMostHelpers = 6, kMostBlocks = 8;   // blocks: that wait or are in work, 4 MB each
    explicit BlockPacker(std::size_t helpers) : alone_(helpers == 0), packing_(helpers) {}
    bool Send(PackedListWriter& list, PlainBlock&& block);   // waits while there are too many. False: one could not be packed
    bool Take();                                             // the oldest goes to its list
    double PackingMs() const { return packingMs_; }          // of all threads
    double WaitedMs() const { return waitedMs_; }            // the lists' thread, for a block or packing one itself
    std::size_t Blocks() const { return blocks_; }
    std::size_t OwnBlocks() const { return ownBlocks_; }     // that the lists' thread packed itself

private:
    struct Packed {
        std::vector<std::uint8_t> bytes;
        double ms;
        std::thread::id thread;
    };
    const bool alone_;   // each block is packed as it comes
    double packingMs_ = 0, waitedMs_ = 0;
    std::size_t blocks_ = 0, ownBlocks_ = 0;
    std::deque<PackedListWriter*> lists_;   // of the blocks in packing_
    jobs::InOrder<Packed> packing_;
};

// All of these in one: the record of a list whose objects come one by one. It lives until the packer has gone or has given it all its blocks.
class PackedListWriter {
public:
    explicit PackedListWriter(BlockPacker& packer);
    PackedListWriter(const PackedListWriter&) = delete;
    PackedListWriter& operator=(const PackedListWriter&) = delete;
    bool Add(const std::uint8_t* body, std::size_t length) { return blocks_.Add(body, length); }   // as ObjectBlocks::Add
    bool SendLast() { return blocks_.Finish(); }   // there are no more objects
    bool Finish(std::vector<std::uint8_t>& record);

private:
    friend class BlockPacker;
    BlockPacker& packer_;
    std::size_t underWay_ = 0;   // blocks the packer has
    std::vector<std::uint8_t> packed_;
    PackedListIndex index_;
    ObjectBlocks blocks_;
};

// A whole plain list, on this thread. False, and `packed` empty: it is not framed as above (or a checksum is wrong) and must be written plain.
bool PackObjectList(const std::uint8_t* list, std::size_t length, std::vector<std::uint8_t>& packed);

// Unpacking. The record must stay in memory. Every failure leaves a text in `error`, with the block's number where one is at fault.
class PackedObjectList {
public:
    // Checks the end, the index and every block's header, sizes and place; not yet the contents. A plain list of more than `mostPlain`
    // bytes is refused: a made-up record of a few MB can stand for 4 GB of zeros.
    bool Open(const std::uint8_t* record, std::size_t length, std::uint32_t mostPlain, std::string& error);
    std::uint32_t BlockCount() const { return static_cast<std::uint32_t>(blocks_.size()); }
    std::uint32_t PlainSize() const { return plainSize_; }
    std::uint32_t ObjectCount() const { return objects_; }
    std::uint32_t BlockPlace(std::uint32_t block) const { return blocks_[block].place; }        // in the plain list
    std::uint32_t BlockSize(std::uint32_t block) const { return blocks_[block].header.plain; }
    // Writes BlockSize() bytes, of no use when it fails. Any thread.
    bool Unpack(std::uint32_t block, std::uint8_t* out, std::string& error) const;

private:
    struct Block {
        PackedBlockHeader header;
        const std::uint8_t* stored;
        std::uint32_t place;
        std::uint32_t largeSize;   // a first piece: its object's size
    };
    std::vector<Block> blocks_;
    std::uint32_t plainSize_ = 0, objects_ = 0;
};

// False: `list` is empty.
bool UnpackObjectList(const std::uint8_t* record, std::size_t length, std::uint32_t mostPlain, std::vector<std::uint8_t>& list, std::string& error);
