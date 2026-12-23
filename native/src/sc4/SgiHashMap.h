// A map from u32 keys that walks its entries in the order of the SGI / libstdc++ 4.0 __gnu_cxx::hash_map<unsigned long, V>
// the original builds use: buckets sized from __stl_prime_list (100 asked for -> 193), a key's bucket is key % buckets,
// a new entry goes to the FRONT of its bucket chain, and a grow (when the entry count would pass the bucket count) moves
// the old chains front first, each entry to the front of its new bucket. Erase unlinks the entry; buckets never shrink.
// The order matters where the original iterates the map and the result depends on it (the rigid body simulator's
// collision pass resolves pairs sector by sector).
//
// SgiUnorderedMap<K, V> below is the same table with a std::unordered_map-style interface, for code written against that
// interface. The Windows release 1.1.641 keeps these maps in STLport's hash_map, which is this SGI table: the prime list
// at 0x00a829b0 is the one below, and bucket set-up (0x00829bc0) takes the first prime not below the hint.
#pragma once
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace sc4 {

namespace sgi_hash_detail {
// __stl_next_prime: the first prime of the list not below n (the last one when none is).
inline std::size_t NextSize(std::size_t n) {
    static constexpr std::uint32_t kPrimes[] = {53u,       97u,       193u,       389u,       769u,       1543u,       3079u,
                                                6151u,     12289u,    24593u,     49157u,     98317u,     196613u,     393241u,
                                                786433u,   1572869u,  3145739u,   6291469u,   12582917u,  25165843u,   50331653u,
                                                100663319u, 201326611u, 402653189u, 805306457u, 1610612741u, 3221225473u, 4294967291u};
    for (std::uint32_t prime : kPrimes)
        if (prime >= n) return prime;
    return kPrimes[sizeof kPrimes / sizeof kPrimes[0] - 1];
}
}  // namespace sgi_hash_detail

template <class V>
class SgiHashMap {
public:
    struct Node {
        std::uint32_t key = 0;
        V value{};
        Node* next = nullptr;
    };

    explicit SgiHashMap(std::size_t hint = 100) : buckets_(sgi_hash_detail::NextSize(hint), nullptr) {}
    ~SgiHashMap() { Clear(); }
    SgiHashMap(const SgiHashMap&) = delete;
    SgiHashMap& operator=(const SgiHashMap&) = delete;

    std::size_t Size() const { return size_; }
    std::size_t BucketCount() const { return buckets_.size(); }

    V* Find(std::uint32_t key) {
        for (Node* node = buckets_[key % buckets_.size()]; node; node = node->next)
            if (node->key == key) return &node->value;
        return nullptr;
    }

    // hash_map::operator[] (find_or_insert): grows first, then finds or inserts a default value at the bucket front.
    V& operator[](std::uint32_t key) { return *Insert(key, V{}).first; }

    // insert_unique: the existing entry (false) or the new one (true).
    std::pair<V*, bool> Insert(std::uint32_t key, V value) {
        Resize(size_ + 1);
        Node*& head = buckets_[key % buckets_.size()];
        for (Node* node = head; node; node = node->next)
            if (node->key == key) return {&node->value, false};
        auto* node = new Node{key, std::move(value), head};
        head = node;
        ++size_;
        return {&node->value, true};
    }

    bool Erase(std::uint32_t key) {
        Node** link = &buckets_[key % buckets_.size()];
        for (Node* node = *link; node; link = &node->next, node = node->next) {
            if (node->key != key) continue;
            *link = node->next;
            delete node;
            --size_;
            return true;
        }
        return false;
    }

    void Clear() {
        for (Node*& head : buckets_) {
            while (head) {
                Node* next = head->next;
                delete head;
                head = next;
            }
        }
        size_ = 0;
    }

    // begin() .. end(): bucket by bucket, each chain front first.
    template <class F>
    void ForEach(F&& f) {
        for (Node* head : buckets_)
            for (Node* node = head; node; node = node->next) f(node->key, node->value);
    }

private:
    void Resize(std::size_t hint) {
        const std::size_t old = buckets_.size();
        if (hint <= old) return;
        const std::size_t count = sgi_hash_detail::NextSize(hint);
        if (count <= old) return;
        std::vector<Node*> grown(count, nullptr);
        for (Node*& head : buckets_) {
            while (Node* node = head) {
                head = node->next;
                Node*& target = grown[node->key % count];
                node->next = target;
                target = node;
            }
        }
        buckets_.swap(grown);
    }

    std::vector<Node*> buckets_;
    std::size_t size_ = 0;
};

// The SGI table behind an unordered_map-style interface. A key's bucket is its value as a 32-bit unsigned number modulo
// the bucket count (hash<int> and hash<unsigned> are the identity, size_t is 32 bits in the Windows build). Iteration goes
// bucket by bucket, each chain front first; operator[], try_emplace and insert grow the table before they look for the key,
// as hash_map's find_or_insert and insert_unique do. A copy has the source's bucket count and chain order (copy_from).
template <class K, class V>
class SgiUnorderedMap {
    struct Node {
        std::pair<const K, V> kv;
        Node* next;
    };

public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<const K, V>;
    using size_type = std::size_t;

    template <bool Const>
    class Iter {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = std::pair<const K, V>;
        using difference_type = std::ptrdiff_t;
        using pointer = std::conditional_t<Const, const value_type*, value_type*>;
        using reference = std::conditional_t<Const, const value_type&, value_type&>;

        Iter() = default;
        Iter(Node* node, const SgiUnorderedMap* map) : node_(node), map_(map) {}
        template <bool C = Const, class = std::enable_if_t<C>>
        Iter(const Iter<false>& other) : node_(other.node_), map_(other.map_) {}

        reference operator*() const { return node_->kv; }
        pointer operator->() const { return &node_->kv; }
        Iter& operator++() {
            node_ = map_->Next(node_);
            return *this;
        }
        Iter operator++(int) {
            Iter old = *this;
            ++*this;
            return old;
        }
        friend bool operator==(const Iter& a, const Iter& b) { return a.node_ == b.node_; }
        friend bool operator!=(const Iter& a, const Iter& b) { return a.node_ != b.node_; }

    private:
        friend class SgiUnorderedMap;
        friend class Iter<!Const>;
        Node* node_ = nullptr;
        const SgiUnorderedMap* map_ = nullptr;
    };
    using iterator = Iter<false>;
    using const_iterator = Iter<true>;

    explicit SgiUnorderedMap(std::size_t hint = 100) : buckets_(sgi_hash_detail::NextSize(hint), nullptr) {}
    ~SgiUnorderedMap() { clear(); }
    SgiUnorderedMap(const SgiUnorderedMap& other) : buckets_(other.buckets_.size(), nullptr) { CopyFrom(other); }
    SgiUnorderedMap& operator=(const SgiUnorderedMap& other) {
        if (this != &other) {
            clear();
            buckets_.assign(other.buckets_.size(), nullptr);
            CopyFrom(other);
        }
        return *this;
    }
    SgiUnorderedMap(SgiUnorderedMap&& other) noexcept : buckets_(std::move(other.buckets_)), size_(other.size_) {
        other.buckets_.assign(sgi_hash_detail::NextSize(100), nullptr);
        other.size_ = 0;
    }
    SgiUnorderedMap& operator=(SgiUnorderedMap&& other) noexcept {
        if (this != &other) {
            clear();
            buckets_.swap(other.buckets_);
            std::swap(size_, other.size_);
        }
        return *this;
    }

    iterator begin() { return {First(0), this}; }
    iterator end() { return {nullptr, this}; }
    const_iterator begin() const { return {First(0), this}; }
    const_iterator end() const { return {nullptr, this}; }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    std::size_t bucket_count() const { return buckets_.size(); }

    iterator find(const K& key) { return {FindNode(key), this}; }
    const_iterator find(const K& key) const { return {FindNode(key), this}; }
    std::size_t count(const K& key) const { return FindNode(key) ? 1 : 0; }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        Resize(size_ + 1);
        Node*& head = buckets_[Index(key)];
        for (Node* node = head; node; node = node->next)
            if (node->kv.first == key) return {{node, this}, false};
        head = new Node{value_type(std::piecewise_construct, std::forward_as_tuple(key), std::forward_as_tuple(std::forward<Args>(args)...)),
                        head};
        ++size_;
        return {{head, this}, true};
    }
    std::pair<iterator, bool> insert(const value_type& value) { return try_emplace(value.first, value.second); }
    template <class M>
    std::pair<iterator, bool> emplace(const K& key, M&& value) { return try_emplace(key, std::forward<M>(value)); }
    V& operator[](const K& key) { return try_emplace(key).first->second; }
    V& at(const K& key) {
        Node* node = FindNode(key);
        if (!node) throw std::out_of_range("SgiUnorderedMap::at");
        return node->kv.second;
    }
    const V& at(const K& key) const { return const_cast<SgiUnorderedMap*>(this)->at(key); }

    std::size_t erase(const K& key) {
        Node** link = &buckets_[Index(key)];
        for (Node* node = *link; node; link = &node->next, node = node->next) {
            if (node->kv.first != key) continue;
            *link = node->next;
            delete node;
            --size_;
            return 1;
        }
        return 0;
    }
    iterator erase(const_iterator pos) {
        Node* next = Next(pos.node_);
        erase(pos.node_->kv.first);
        return {next, this};
    }

    void clear() {
        for (Node*& head : buckets_) {
            while (head) {
                Node* next = head->next;
                delete head;
                head = next;
            }
        }
        size_ = 0;
    }

private:
    std::size_t Index(const K& key) const { return static_cast<std::uint32_t>(key) % buckets_.size(); }
    Node* First(std::size_t bucket) const {
        for (; bucket < buckets_.size(); ++bucket)
            if (buckets_[bucket]) return buckets_[bucket];
        return nullptr;
    }
    Node* Next(Node* node) const { return node->next ? node->next : First(Index(node->kv.first) + 1); }
    Node* FindNode(const K& key) const {
        for (Node* node = buckets_[Index(key)]; node; node = node->next)
            if (node->kv.first == key) return node;
        return nullptr;
    }
    void CopyFrom(const SgiUnorderedMap& other) {
        for (std::size_t i = 0; i < other.buckets_.size(); ++i) {
            Node** tail = &buckets_[i];
            for (const Node* node = other.buckets_[i]; node; node = node->next) {
                *tail = new Node{node->kv, nullptr};
                tail = &(*tail)->next;
            }
        }
        size_ = other.size_;
    }
    void Resize(std::size_t hint) {
        const std::size_t old = buckets_.size();
        if (hint <= old) return;
        const std::size_t count = sgi_hash_detail::NextSize(hint);
        if (count <= old) return;
        std::vector<Node*> grown(count, nullptr);
        for (Node*& head : buckets_) {
            while (Node* node = head) {
                head = node->next;
                Node*& target = grown[static_cast<std::uint32_t>(node->kv.first) % count];
                node->next = target;
                target = node;
            }
        }
        buckets_.swap(grown);
    }

    std::vector<Node*> buckets_;
    std::size_t size_ = 0;
};

}  // namespace sc4
