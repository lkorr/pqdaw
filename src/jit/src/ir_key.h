#pragma once

// SW.J6: a stage code's key from its IR directly (compiler.cpp "PX.5"): one walk over its functions' instructions,
// hashing everything the bitcode of the code's module would hold that can change its machine code — types, opcodes,
// operands (values by their place in the function, constants by value, the functions they call by name, or by the
// callee code's key and index), flags, alignments, predicates, attributes, metadata — and nothing that cannot (value
// and block names). Two codes with the same key compile to the same object, so a hit (an edit's unchanged stages)
// needs no clone of the module and no bitcode (SW.J5: 20–35 ms per edit of the ticket unit; the walk is ~1 ms).
// Not RT code: the compiler thread.

#include <llvm/ADT/ArrayRef.h>
#include <llvm/IR/Function.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "cache.h"

namespace pq::jit::detail {

// `fns`: the code's functions in order (fns[0] its top function). `callee(f, key, index)`: for a function defined in
// another stage code, that code's key and the function's index in it (true), else false (a declaration: hashed by name,
// type and attributes). `scratch`: the byte stream, reused across calls. The result does not depend on the context the
// functions live in (types and metadata hashed by content). Empty when the IR holds something the walk does not
// describe (the caller then keys the code by its bitcode; `failLine`: where in ir_key.cpp the walk gave up).
std::optional<Key> irKey(llvm::ArrayRef<llvm::Function*> fns, const std::function<bool(const llvm::Function*, Key&, uint32_t&)>& callee,
                         std::vector<uint8_t>& scratch, uint32_t* failLine = nullptr);

}  // namespace pq::jit::detail
