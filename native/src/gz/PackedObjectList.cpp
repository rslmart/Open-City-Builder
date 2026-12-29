#include "gz/PackedObjectList.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

#include <zlib.h>

#include "platform/PerfLog.h"
#include "rz/nRZHash.h"

namespace {

using Header = PackedBlockHeader;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t kFrame = 8, kSmallestObject = 12, kEnd = 12;   // size and checksum; those and the id; a list's end
static_assert(std::endian::native == std::endian::little);   // headers and numbers are copied as they are

std::uint32_t Get32(const std::uint8_t* p) {
    std::uint32_t value;
    std::memcpy(&value, p, 4);
    return value;
}
void Put32(std::uint8_t* p, std::uint32_t value) { std::memcpy(p, &value, 4); }

std::uint32_t ObjectChecksum(const std::uint8_t* object, std::uint32_t size) {   // as cSC4COMSerializer::SaveClassObjects
    return nRZHash::CRC32(object + kFrame, std::min(size - kFrame, 250000u));
}

std::uint32_t BlockCheck(const Header& header, const std::uint8_t* stored) {
    const uLong check = crc32(0, reinterpret_cast<const Bytef*>(&header), offsetof(Header, check));
    return static_cast<std::uint32_t>(crc32(check, stored, header.stored));
}

// The unpacked size of a block's contents: whole objects have their size (4 bytes) in place of the frame.
std::uint32_t ContentsSize(const Header& header) {
    return header.kind == Header::kObjects ? header.plain - header.objects * (kFrame - 4) : header.plain;
}

// Calls visit with the place of every body byte of a block of whole objects, column by column.
template <class Visit>
void InColumns(const std::vector<std::uint32_t>& sizes, Visit visit) {
    std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>> groups;   // a size and the places of its objects
    std::unordered_map<std::uint32_t, std::size_t> groupOf;
    std::uint32_t place = 0;
    for (const std::uint32_t size : sizes) {
        const auto [found, isNew] = groupOf.try_emplace(size, groups.size());
        if (isNew) groups.push_back({size, {}});
        groups[found->second].second.push_back(place);
        place += size;
    }
    for (const auto& [size, places] : groups)
        for (std::uint32_t k = kFrame; k < size; ++k)
            for (const std::uint32_t at : places) visit(at + k);
}

}  // namespace

bool ObjectBlocks::Send() {
    open_.number = blocks_++;
    PlainBlock full = std::move(open_);
    open_ = {};
    return sink_(std::move(full));
}

bool ObjectBlocks::Add(const std::uint8_t* body, std::size_t length) {
    if (length < kSmallestObject - kFrame || length > UINT32_MAX || total_ + kFrame + length > UINT32_MAX) return false;
    const std::uint32_t size = static_cast<std::uint32_t>(length) + kFrame;
    if (!open_.bytes.empty() && open_.bytes.size() + size > Header::kBlockSize && !Send()) return false;
    total_ += size;
    std::uint8_t frame[kFrame] = {};
    Put32(frame, size);
    if (size > Header::kBlockSize) Put32(frame + 4, nRZHash::CRC32(body, 250000));
    open_.sizes.push_back(size);
    open_.bytes.insert(open_.bytes.end(), frame, frame + kFrame);
    if (size <= Header::kBlockSize) {
        open_.bytes.insert(open_.bytes.end(), body, body + length);
        return true;
    }
    open_.kind = Header::kFirstPiece;
    while (length != 0) {
        const std::size_t part = std::min(length, Header::kBlockSize - open_.bytes.size());
        open_.bytes.insert(open_.bytes.end(), body, body + part);
        body += part;
        length -= part;
        if (!Send()) return false;
        if (length != 0) open_.kind = Header::kNextPiece;
    }
    return true;
}

std::vector<std::uint8_t> PackBlock(const PlainBlock& block) {
    Bytes sorted;
    if (block.kind == Header::kObjects) {
        sorted.resize(block.bytes.size() - block.sizes.size() * (kFrame - 4));
        std::uint8_t* to = sorted.data();
        for (int shift = 0; shift < 32; shift += 8)
            for (const std::uint32_t size : block.sizes) *to++ = static_cast<std::uint8_t>(size >> shift);
        InColumns(block.sizes, [&](std::uint32_t at) { *to++ = block.bytes[at]; });
    }
    const Bytes& contents = block.kind == Header::kObjects ? sorted : block.bytes;
    uLongf stored = compressBound(static_cast<uLong>(contents.size()));
    Bytes packed(sizeof(Header) + stored);
    if (compress2(packed.data() + sizeof(Header), &stored, contents.data(), static_cast<uLong>(contents.size()), Z_BEST_SPEED) != Z_OK) return {};
    Header header{Header::kBlockMagic, Header::kZlib, block.kind, block.number, static_cast<std::uint32_t>(block.sizes.size()),
                  static_cast<std::uint32_t>(block.bytes.size()), static_cast<std::uint32_t>(stored), 0};
    header.check = BlockCheck(header, packed.data() + sizeof(Header));
    std::memcpy(packed.data(), &header, sizeof(Header));
    packed.resize(sizeof(Header) + stored);
    packed.shrink_to_fit();   // it may wait for its turn to be written
    return packed;
}

void PackedListIndex::Add(const std::vector<std::uint8_t>& packedBlock) {
    bytes_.insert(bytes_.end(), packedBlock.begin(), packedBlock.begin() + sizeof(Header));
}

std::vector<std::uint8_t> PackedListIndex::Finish() {
    const std::size_t index = bytes_.size();
    bytes_.resize(index + kEnd);
    Put32(&bytes_[index], Header::kListMagic);
    Put32(&bytes_[index + 4], static_cast<std::uint32_t>(index / sizeof(Header)));
    Put32(&bytes_[index + 8], static_cast<std::uint32_t>(crc32(0, bytes_.data(), static_cast<uInt>(index + 8))));
    return std::move(bytes_);
}

bool BlockPacker::Send(PackedListWriter& list, PlainBlock&& block) {
    while (lists_.size() >= kMostBlocks)
        if (!Take()) return false;
    packing_.Push([block = std::move(block)] {
        const double start = platform::PerfNowMs();
        Bytes bytes = PackBlock(block);
        return Packed{std::move(bytes), platform::PerfNowMs() - start, std::this_thread::get_id()};
    });
    lists_.push_back(&list);
    ++list.underWay_;
    ++blocks_;
    return !alone_ || Take();
}

bool BlockPacker::Take() {
    const double start = platform::PerfNowMs();
    const std::optional<Packed> packed = packing_.Take();
    waitedMs_ += platform::PerfNowMs() - start;
    PackedListWriter& list = *lists_.front();
    lists_.pop_front();
    --list.underWay_;
    if (!packed || packed->bytes.empty()) return false;
    packingMs_ += packed->ms;
    ownBlocks_ += packed->thread == std::this_thread::get_id();
    list.packed_.insert(list.packed_.end(), packed->bytes.begin(), packed->bytes.end());
    list.index_.Add(packed->bytes);
    return true;
}

PackedListWriter::PackedListWriter(BlockPacker& packer)
    : packer_(packer), blocks_([this](PlainBlock&& block) { return packer_.Send(*this, std::move(block)); }) {}

bool PackedListWriter::Finish(std::vector<std::uint8_t>& record) {
    if (!SendLast()) return false;
    while (underWay_ != 0)
        if (!packer_.Take()) return false;
    const Bytes end = index_.Finish();
    packed_.insert(packed_.end(), end.begin(), end.end());
    record = std::move(packed_);
    return record.size() <= UINT32_MAX;
}

bool PackObjectList(const std::uint8_t* list, std::size_t length, std::vector<std::uint8_t>& packed) {
    packed.clear();
    BlockPacker packer(0);
    PackedListWriter writer(packer);
    while (length != 0) {
        if (length < kSmallestObject) return false;
        const std::uint32_t size = Get32(list);
        if (size < kSmallestObject || size > length || Get32(list + 4) != ObjectChecksum(list, size)) return false;
        if (!writer.Add(list + kFrame, size - kFrame)) return false;
        list += size;
        length -= size;
    }
    return writer.Finish(packed);
}

bool PackedObjectList::Open(const std::uint8_t* record, std::size_t length, std::uint32_t mostPlain, std::string& error) {
    blocks_.clear();
    plainSize_ = objects_ = 0;
    const auto refuse = [&](const std::string& why) {
        blocks_.clear();
        plainSize_ = objects_ = 0;
        error = why;
        return false;
    };
    if (length < kEnd || Get32(record + length - kEnd) != Header::kListMagic) return refuse("the packed list has no end");
    const std::uint32_t count = Get32(record + length - kEnd + 4);
    if (count > (length - kEnd) / (2 * sizeof(Header))) return refuse("the packed list is too short for its blocks");
    const std::size_t blocksEnd = length - kEnd - count * sizeof(Header);
    if (crc32(0, record + blocksEnd, static_cast<uInt>(count * sizeof(Header) + 8)) != Get32(record + length - 4)) return refuse("the packed list's index is damaged");

    blocks_.reserve(count);
    std::size_t at = 0;
    std::uint64_t place = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto refuseBlock = [&](const char* why) { return refuse("block " + std::to_string(i) + ": " + why); };
        Header h;
        std::memcpy(&h, record + blocksEnd + i * sizeof(Header), sizeof(Header));
        if (h.magic != Header::kBlockMagic || h.number != i) return refuseBlock("not the block that belongs here");
        if (h.packer != Header::kZlib) return refuseBlock("an unknown packer");
        if (blocksEnd - at < sizeof(Header) || h.stored > blocksEnd - at - sizeof(Header)) return refuseBlock("it goes past the end");
        if (std::memcmp(&h, record + at, sizeof(Header)) != 0) return refuseBlock("its header is not the one in the index");
        if (h.plain == 0 || h.plain > Header::kBlockSize) return refuseBlock("an impossible size");
        const bool afterFullPiece = i != 0 && blocks_.back().header.kind != Header::kObjects && blocks_.back().header.plain == Header::kBlockSize;
        const bool objectsFit = h.kind == Header::kObjects      ? h.objects != 0 && h.objects <= h.plain / kSmallestObject
                                : h.kind == Header::kFirstPiece ? h.objects == 1 && h.plain == Header::kBlockSize && i + 1 < count
                                                                : h.kind == Header::kNextPiece && h.objects == 0 && afterFullPiece;
        if (!objectsFit || (i != 0 && blocks_.back().header.kind == Header::kFirstPiece && h.kind != Header::kNextPiece)) return refuseBlock("impossible objects");
        // a zlib stream grows to at most 1032 times its size: made-up sizes ask for no more memory than that
        if (ContentsSize(h) / 1100 > h.stored) return refuseBlock("more than its bytes can hold");
        if (place + h.plain > mostPlain) return refuseBlock("the list is too long");
        blocks_.push_back({h, record + at + sizeof(Header), static_cast<std::uint32_t>(place), 0});
        at += sizeof(Header) + h.stored;
        place += h.plain;
        objects_ += h.objects;
    }
    if (at != blocksEnd) return refuse("bytes that belong to no block");
    plainSize_ = static_cast<std::uint32_t>(place);
    std::uint32_t pieces = 0;   // of the object whose first piece comes next, from the back
    for (auto block = blocks_.rbegin(); block != blocks_.rend(); ++block) {
        pieces = block->header.kind == Header::kObjects ? 0 : pieces + block->header.plain;
        if (block->header.kind == Header::kFirstPiece) block->largeSize = std::exchange(pieces, 0);
    }
    return true;
}

bool PackedObjectList::Unpack(std::uint32_t block, std::uint8_t* out, std::string& error) const {
    const auto& [h, stored, place, largeSize] = blocks_[block];
    const auto refuse = [&](const char* why) {
        error = "block " + std::to_string(block) + ": " + why;
        return false;
    };
    if (BlockCheck(h, stored) != h.check) return refuse("damaged");
    const bool objects = h.kind == Header::kObjects;
    Bytes sorted(objects ? ContentsSize(h) : 0);
    std::uint8_t* const contents = objects ? sorted.data() : out;
    uLongf made = ContentsSize(h);
    uLong used = h.stored;
    if (uncompress2(contents, &made, stored, &used) != Z_OK || made != ContentsSize(h) || used != h.stored) return refuse("its contents do not unpack to their size");
    if (h.kind == Header::kFirstPiece && (Get32(out) != largeSize || Get32(out + 4) != ObjectChecksum(out, largeSize))) return refuse("not the start of its object");
    if (!objects) return true;

    std::vector<std::uint32_t> sizes(h.objects);
    const std::uint8_t* from = contents;
    for (int shift = 0; shift < 32; shift += 8)
        for (std::uint32_t& size : sizes) size |= static_cast<std::uint32_t>(*from++) << shift;
    std::uint32_t rest = h.plain;
    for (const std::uint32_t size : sizes) {
        if (size < kSmallestObject || size > rest) return refuse("its objects do not fit");
        rest -= size;
    }
    if (rest != 0) return refuse("its objects do not fill it");
    InColumns(sizes, [&](std::uint32_t at) { out[at] = *from++; });
    for (const std::uint32_t size : sizes) {
        Put32(out, size);
        Put32(out + 4, ObjectChecksum(out, size));
        out += size;
    }
    return true;
}

bool UnpackObjectList(const std::uint8_t* record, std::size_t length, std::uint32_t mostPlain, std::vector<std::uint8_t>& list, std::string& error) {
    list.clear();
    PackedObjectList packed;
    if (!packed.Open(record, length, mostPlain, error)) return false;
    Bytes out(packed.PlainSize());
    for (std::uint32_t i = 0; i < packed.BlockCount(); ++i)
        if (!packed.Unpack(i, out.data() + packed.BlockPlace(i), error)) return false;
    list = std::move(out);
    return true;
}
