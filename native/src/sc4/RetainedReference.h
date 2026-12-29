// A serialized object reference that a city file carries and the port does not model yet (a simulator's grids, the
// occupants of its producers, its pipes): the object is kept as it was read and written back unchanged, so a saved city
// stays in step with the readers and keeps the object (the class record of the referenced object is written by the
// serializer as soon as the reference is).
#pragma once
#include <cstdint>
#include <vector>

#include "gz/cIGZUnknown.h"
#include "rz/cRZAutoRefCount.h"
#include "sc4/DBSegment.h"

namespace sc4 {

class cRetainedReference {
public:
    // SC4ReadGZSerializable(stream, cIGZUnknown, ...): the id (and class id) are consumed; a null reference keeps nothing.
    // iid: the interface the original asks the read for; an object without it reads as null there, so it is dropped.
    bool Read(cIGZIStream& stream, std::uint32_t iid = 1) {
        void* raw = nullptr;
        const bool ok = SC4ReadGZSerializable(stream, 1, &raw, false);
        object_ = static_cast<cIGZUnknown*>(raw);
        if (raw) static_cast<cIGZUnknown*>(raw)->Release();   // the read's own reference (object_ holds one)
        if (raw && iid != 1) {
            void* typed = nullptr;
            if (static_cast<cIGZUnknown*>(raw)->QueryInterface(iid, &typed) && typed)
                static_cast<cIGZUnknown*>(typed)->Release();
            else
                object_ = cRZAutoRefCount<cIGZUnknown>();
        }
        return ok;
    }
    bool Write(cIGZOStream& stream) const { return SC4WriteGZSerializable(stream, object_.get()); }
    cIGZUnknown* get() const { return object_.get(); }
    cRetainedReference() = default;
    explicit cRetainedReference(cIGZUnknown* object) : object_(object) {}
    void reset(cIGZUnknown* object) { object_ = cRZAutoRefCount<cIGZUnknown>(object); }   // holds its own reference

private:
    cRZAutoRefCount<cIGZUnknown> object_;
};

using cRetainedReferences = std::vector<cRetainedReference>;

}  // namespace sc4
