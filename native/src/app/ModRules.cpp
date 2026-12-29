#include "app/ModRules.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace native::mods {

namespace {

std::size_t ValueSize(std::uint16_t type) {
    switch (type) {
        case kUint8: case kBool: case 0xc00: return 1;
        case kUint16: return 2;
        case kSint64: return 8;
        default: return 4;
    }
}

double ReadValue(const std::uint8_t* at, std::uint16_t type) {
    switch (type) {
        case kUint8: case kBool: case 0xc00: return *at;
        case kUint16: { std::uint16_t v; std::memcpy(&v, at, 2); return v; }
        case kSint32: { std::int32_t v; std::memcpy(&v, at, 4); return v; }
        case kSint64: { std::int64_t v; std::memcpy(&v, at, 8); return static_cast<double>(v); }
        case kFloat: { float v; std::memcpy(&v, at, 4); return v; }
        default: { std::uint32_t v; std::memcpy(&v, at, 4); return v; }
    }
}

void WriteValue(std::vector<std::uint8_t>& out, double v, std::uint16_t type) {
    const std::size_t size = ValueSize(type);
    out.resize(out.size() + size);
    std::uint8_t* at = &out[out.size() - size];
    if (type == kFloat) {
        const float f = static_cast<float>(v);
        std::memcpy(at, &f, 4);
    } else if (type == kBool) {
        *at = v != 0.0 ? 1 : 0;
    } else {
        const auto i = static_cast<std::int64_t>(std::llround(v));
        std::memcpy(at, &i, size);   // little-endian: the low bytes
    }
}

bool IsInteger(std::uint16_t type) { return type != kFloat; }

// One rule over one record.
void ApplyRule(const Rule& rule, double strength, double ratio, Record& record) {
    Property* property = record.Find(rule.property);
    if (rule.op == Rule::Remove) {
        if (property) record.properties.erase(record.properties.begin() + (property - record.properties.data()));
        return;
    }
    if (rule.op == Rule::Set) {
        if (!property) {
            record.properties.push_back({rule.property, rule.valueType, rule.list, {}});
            property = &record.properties.back();
        }
        std::vector<double> values(rule.values.size());
        for (std::size_t i = 0; i < values.size(); ++i) {
            const double shipped = i < property->values.size() ? property->values[i] : 0.0;
            if (rule.proportional) values[i] = rule.values[i] * ratio;
            else values[i] = strength == 1.0 ? rule.values[i] : shipped + (rule.values[i] - shipped) * strength;
            if (IsInteger(rule.valueType)) values[i] = std::round(values[i]);
        }
        property->values = std::move(values);
        property->type = rule.valueType;   // as the mod stores it
        property->list = rule.list;
        return;
    }
    if (rule.op == Rule::SetPairs) {   // whole values at any strength
        if (!property) {
            record.properties.push_back({rule.property, kUint32, true, {}});
            property = &record.properties.back();
        }
        for (std::size_t i = 0; i + 1 < rule.values.size(); i += 2) {
            std::size_t at = 0;
            while (at + 1 < property->values.size() && property->values[at] != rule.values[i]) at += 2;
            if (at + 1 >= property->values.size()) property->values.insert(property->values.end(), {rule.values[i], 0.0});
            property->values[at + 1] = rule.values[i + 1];
        }
        return;
    }
    if (!property) return;
    const double factor = 1.0 + (rule.factor - 1.0) * strength;
    const int end = rule.count < 0 ? static_cast<int>(property->values.size())
                                   : std::min(static_cast<int>(property->values.size()), rule.first + rule.count * rule.stride);
    for (int i = rule.first; i < end; i += rule.stride) {
        double& v = property->values[static_cast<std::size_t>(i)];
        v *= factor;
        if (IsInteger(property->type)) v = std::round(v);
        if (rule.property == 0x27812834) v = std::min(v, 65535.0);   // the game keeps a building's capacity in 16 bits
    }
}

}  // namespace

double Amount::Clamp(double v) const {
    if (!Present()) return v;
    v = std::clamp(v, min, max);
    if (step > 0) v = min + std::round((v - min) / step) * step;
    return std::clamp(v, min, max);
}

std::string Amount::Text(double v) const {
    char text[64];
    std::snprintf(text, sizeof text, format, Clamp(v));
    std::string out = text;
    if (thousands) {
        std::size_t digits = 0;
        while (digits < out.size() && out[digits] >= '0' && out[digits] <= '9') ++digits;
        for (std::size_t at = digits; at > 3; at -= 3) out.insert(at - 3, ",");
    }
    return out;
}

Property* Record::Find(std::uint32_t id) {
    for (Property& p : properties)
        if (p.id == id) return &p;
    return nullptr;
}

bool Parse(const std::vector<std::uint8_t>& data, Record& out) {
    if (data.size() < 24 || (std::memcmp(data.data(), "EQZB", 4) != 0 && std::memcmp(data.data(), "CQZB", 4) != 0)) return false;
    out.head.assign(data.begin(), data.begin() + 20);
    out.properties.clear();
    std::uint32_t count;
    std::memcpy(&count, &data[20], 4);
    std::size_t at = 24;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (at + 9 > data.size()) return false;
        Property p;
        std::uint16_t keyType;
        std::memcpy(&p.id, &data[at], 4);
        std::memcpy(&p.type, &data[at + 4], 2);
        std::memcpy(&keyType, &data[at + 6], 2);
        p.list = keyType == 0x80;
        std::size_t n = 1;
        at += 9;
        if (p.list) {
            if (at + 4 > data.size()) return false;
            std::uint32_t listCount;
            std::memcpy(&listCount, &data[at], 4);
            n = listCount;
            at += 4;
        }
        const std::size_t size = ValueSize(p.type);
        if (n > (data.size() - at) / size) return false;
        if (p.type == 0xc00) {   // a string: kept as its bytes
            for (std::size_t k = 0; k < n; ++k) p.values.push_back(data[at + k]);
        } else {
            for (std::size_t k = 0; k < n; ++k) p.values.push_back(ReadValue(&data[at + k * size], p.type));
        }
        at += n * size;
        out.properties.push_back(std::move(p));
    }
    return true;
}

std::vector<std::uint8_t> Encode(const Record& record) {
    std::vector<std::uint8_t> out = record.head;
    out.resize(24);
    const auto count = static_cast<std::uint32_t>(record.properties.size());
    std::memcpy(&out[20], &count, 4);
    for (const Property& p : record.properties) {
        const std::uint16_t keyType = p.list ? 0x80 : 0;
        const std::size_t at = out.size();
        out.resize(at + 9);
        std::memcpy(&out[at], &p.id, 4);
        std::memcpy(&out[at + 4], &p.type, 2);
        std::memcpy(&out[at + 6], &keyType, 2);
        out[at + 8] = 0;
        if (p.list) {
            const auto n = static_cast<std::uint32_t>(p.values.size());
            out.resize(out.size() + 4);
            std::memcpy(&out[out.size() - 4], &n, 4);
        }
        for (double v : p.values) {
            if (p.type == 0xc00) out.push_back(static_cast<std::uint8_t>(v));
            else WriteValue(out, v, p.type);
        }
    }
    return out;
}

void Apply(const std::vector<Rule>& rules, double strength, const RecordSource& source, std::map<Key, Record>& records,
           std::vector<Key>* missing, double ratio) {
    for (const Rule& rule : rules) {
        double t = rule.followsAmount ? strength : 1.0;
        if (rule.upToModded) t = std::min(t, 1.0);
        if (strength < rule.minStrength) continue;
        const Selector& s = rule.select;
        const std::vector<std::uint32_t> instances = s.instances.empty() && source.list ? source.list(s.type, s.group) : s.instances;
        const auto applies = [&](Record& record) {
            const Property* has = s.having ? record.Find(s.having) : nullptr;
            if (s.having && !has) return false;
            double top = 0;
            for (std::size_t i = 0; s.topPair && has && i + 1 < has->values.size(); i += 2) top = std::max(top, has->values[i]);
            return top == s.topPair && !(rule.op == Rule::Scale && rule.onlyIfPresent && !record.Find(rule.property));
        };
        for (std::uint32_t instance : instances) {
            const Key key{s.type, s.group, instance};
            auto it = records.find(key);
            if (it == records.end()) {
                std::vector<std::uint8_t> bytes;
                Record record;
                if (!source.load || !source.load(key, bytes) || !Parse(bytes, record)) {
                    if (missing && !s.instances.empty()) missing->push_back(key);
                    continue;
                }
                if (!applies(record)) continue;
                it = records.emplace(key, std::move(record)).first;
            } else {
                if (!applies(it->second)) continue;
            }
            ApplyRule(rule, t, rule.followsAmount ? ratio : 1.0, it->second);
        }
    }
}

}  // namespace native::mods
