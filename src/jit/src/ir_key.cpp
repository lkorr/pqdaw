// SW.J6: a stage code's key from its IR (ir_key.h).
#include "ir_key.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Metadata.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/Support/xxhash.h>

#include <cstring>
#include <string>

namespace pq::jit::detail {

namespace {

class Hasher {
public:
  Hasher(std::vector<uint8_t>& out, const std::function<bool(const llvm::Function*, Key&, uint32_t&)>& callee)
      : out_(out), callee_(callee) {}

  // False: something the walk does not describe (the caller keys the code by its bitcode instead).
  bool functions(llvm::ArrayRef<llvm::Function*> fns) {
    if (fns.empty()) return fail(__LINE__);
    const llvm::Module* m = fns[0]->getParent();
    str(m->getDataLayoutStr());
    str(m->getTargetTriple().str());
    for (uint32_t i = 0; i < fns.size(); ++i) own_[fns[i]] = i;
    put<uint32_t>(static_cast<uint32_t>(fns.size()));
    for (llvm::Function* f : fns)
      if (!function(*f)) return fail(__LINE__);
    return ok_;
  }

  uint32_t failLine = 0;  // the first construct the walk does not describe (its line here)

private:
  bool fail(uint32_t line) {
    if (ok_) failLine = line;
    ok_ = false;
    return false;
  }
  template <class T>
  void put(T v) {
    static_assert(std::is_trivially_copyable_v<T>);
    const size_t at = out_.size();
    out_.resize(at + sizeof(T));
    std::memcpy(out_.data() + at, &v, sizeof(T));
  }
  void bytes(const void* p, size_t n) {
    put<uint64_t>(n);
    const size_t at = out_.size();
    out_.resize(at + n);
    if (n) std::memcpy(out_.data() + at, p, n);
  }
  void str(llvm::StringRef s) { bytes(s.data(), s.size()); }
  void key(const Key& k) {
    put(k.lo);
    put(k.hi);
  }
  // Hashes what `fill` writes into a stream of its own (cached by pointer: types, attribute lists, constants).
  template <class F>
  Key sub(F&& fill) {
    std::vector<uint8_t> saved;
    saved.swap(out_);
    out_.clear();
    fill();
    const llvm::XXH128_hash_t h = llvm::xxh3_128bits(out_.data(), out_.size());
    saved.swap(out_);
    return {h.low64, h.high64};
  }

  void type(llvm::Type* t) {
    if (auto it = types_.find(t); it != types_.end()) return key(it->second);
    const Key k = sub([&] {
      put<uint8_t>(static_cast<uint8_t>(t->getTypeID()));
      switch (t->getTypeID()) {
        case llvm::Type::IntegerTyID: put<uint32_t>(t->getIntegerBitWidth()); break;
        case llvm::Type::PointerTyID: put<uint32_t>(t->getPointerAddressSpace()); break;
        case llvm::Type::FixedVectorTyID:
        case llvm::Type::ScalableVectorTyID: {
          auto* v = llvm::cast<llvm::VectorType>(t);
          put<uint32_t>(v->getElementCount().getKnownMinValue());
          type(v->getElementType());
          break;
        }
        case llvm::Type::ArrayTyID:
          put<uint64_t>(t->getArrayNumElements());
          type(t->getArrayElementType());
          break;
        case llvm::Type::StructTyID: {
          auto* s = llvm::cast<llvm::StructType>(t);
          put<uint8_t>(s->isPacked() ? 1 : 0);
          put<uint8_t>(s->isLiteral() ? 1 : 0);
          if (!s->isLiteral()) str(s->getName());
          put<uint32_t>(s->getNumElements());
          for (llvm::Type* e : s->elements()) type(e);
          break;
        }
        case llvm::Type::FunctionTyID: {
          auto* f = llvm::cast<llvm::FunctionType>(t);
          put<uint8_t>(f->isVarArg() ? 1 : 0);
          type(f->getReturnType());
          put<uint32_t>(f->getNumParams());
          for (llvm::Type* p : f->params()) type(p);
          break;
        }
        case llvm::Type::TargetExtTyID:
        case llvm::Type::TypedPointerTyID: fail(__LINE__); break;
        default: break;  // the scalar float types, void, label, metadata, token, x86_amx: the id says it all
      }
    });
    types_.try_emplace(t, k);
    key(k);
  }

  void attributes(const llvm::AttributeList& al) {
    void* raw = al.getRawPointer();
    if (auto it = attrs_.find(raw); it != attrs_.end()) return key(it->second);
    const Key k = sub([&] {
      for (unsigned idx : al.indexes()) {
        const llvm::AttributeSet as = al.getAttributes(idx);
        if (!as.hasAttributes()) continue;
        put<uint32_t>(idx);
        for (const llvm::Attribute& a : as) {
          str(a.getAsString());
          if (a.isTypeAttribute() && a.getValueAsType() != nullptr) type(a.getValueAsType());
        }
        put<uint32_t>(0xFFFFFFFFu);
      }
    });
    attrs_.try_emplace(raw, k);
    key(k);
  }

  void constant(const llvm::Constant* c) {
    if (auto it = consts_.find(c); it != consts_.end()) return key(it->second);
    const Key k = sub([&] {
      put<uint8_t>(static_cast<uint8_t>(c->getValueID()));
      type(c->getType());
      if (auto* ci = llvm::dyn_cast<llvm::ConstantInt>(c)) {
        const llvm::APInt& v = ci->getValue();
        bytes(v.getRawData(), v.getNumWords() * sizeof(uint64_t));
      } else if (auto* cf = llvm::dyn_cast<llvm::ConstantFP>(c)) {
        const llvm::APInt v = cf->getValueAPF().bitcastToAPInt();
        bytes(v.getRawData(), v.getNumWords() * sizeof(uint64_t));
      } else if (auto* cd = llvm::dyn_cast<llvm::ConstantDataSequential>(c)) {
        str(cd->getRawDataValues());
      } else if (llvm::isa<llvm::ConstantAggregate>(c)) {
        put<uint32_t>(c->getNumOperands());
        for (const llvm::Use& u : c->operands()) value(u.get());
      } else if (auto* f = llvm::dyn_cast<llvm::Function>(c)) {
        functionRef(f);
      } else if (auto* ce = llvm::dyn_cast<llvm::ConstantExpr>(c)) {
        put<uint32_t>(ce->getOpcode());
        put<uint32_t>(ce->getRawSubclassOptionalData());
        if (auto* gep = llvm::dyn_cast<llvm::GEPOperator>(ce)) type(gep->getSourceElementType());
        else if (ce->getOpcode() != llvm::Instruction::BitCast && ce->getOpcode() != llvm::Instruction::IntToPtr &&
                 ce->getOpcode() != llvm::Instruction::PtrToInt && ce->getOpcode() != llvm::Instruction::AddrSpaceCast &&
                 !llvm::Instruction::isBinaryOp(ce->getOpcode()))
          fail(__LINE__);  // (not generated: a shuffle / compare expression would need its extra data)
        put<uint32_t>(ce->getNumOperands());
        for (const llvm::Use& u : ce->operands()) value(u.get());
      } else if (llvm::isa<llvm::UndefValue>(c) || llvm::isa<llvm::ConstantPointerNull>(c) ||
                 llvm::isa<llvm::ConstantAggregateZero>(c) || llvm::isa<llvm::ConstantTokenNone>(c)) {
        // the value id and type say it all (undef / poison / null / zeroinitializer)
      } else {
        fail(__LINE__);  // global variables, block addresses, ptrauth, …: not generated
      }
    });
    consts_.try_emplace(c, k);
    key(k);
  }

  void functionRef(const llvm::Function* f) {
    if (auto it = own_.find(f); it != own_.end()) {
      put<uint8_t>('o');
      put<uint32_t>(it->second);
      return;
    }
    Key k;
    uint32_t index = 0;
    if (callee_(f, k, index)) {
      put<uint8_t>('c');
      key(k);
      put<uint32_t>(index);
      return;
    }
    if (!f->isDeclaration()) {  // defined in no stage code we know of (never expected)
      fail(__LINE__);
      return;
    }
    put<uint8_t>('d');
    str(f->getName());
    type(f->getFunctionType());
    put<uint32_t>(f->getCallingConv());
    attributes(f->getAttributes());
  }

  void metadata(const llvm::Metadata* md) {
    if (md == nullptr) return put<uint8_t>(0);
    put<uint8_t>(static_cast<uint8_t>(md->getMetadataID() + 1));
    if (auto* s = llvm::dyn_cast<llvm::MDString>(md)) return str(s->getString());
    if (auto* cam = llvm::dyn_cast<llvm::ConstantAsMetadata>(md)) return constant(cam->getValue());
    if (auto* lam = llvm::dyn_cast<llvm::LocalAsMetadata>(md)) return value(lam->getValue());
    auto* n = llvm::dyn_cast<llvm::MDNode>(md);
    if (n == nullptr || !llvm::isa<llvm::MDTuple>(n)) {  // (DI nodes, argument lists: not generated)
      fail(__LINE__);
      return;
    }
    if (auto it = mdNum_.find(n); it != mdNum_.end()) {  // seen (a loop id refers to itself)
      put<uint8_t>('r');
      put<uint32_t>(it->second);
      return;
    }
    mdNum_.try_emplace(n, static_cast<uint32_t>(mdNum_.size()));
    put<uint8_t>(n->isDistinct() ? 'D' : 'U');
    put<uint32_t>(n->getNumOperands());
    for (const llvm::MDOperand& o : n->operands()) metadata(o.get());
  }

  // An operand: a local (argument, block, instruction) by its number in this function, else by content.
  void value(const llvm::Value* v) {
    if (auto it = local_.find(v); it != local_.end()) {
      put<uint8_t>('l');
      put<uint32_t>(it->second);
      return;
    }
    if (auto* c = llvm::dyn_cast<llvm::Constant>(v)) {
      put<uint8_t>('k');
      return constant(c);
    }
    if (auto* mav = llvm::dyn_cast<llvm::MetadataAsValue>(v)) {
      put<uint8_t>('m');
      return metadata(mav->getMetadata());
    }
    fail(__LINE__);  // inline asm, a value of another function: not generated
  }

  bool function(llvm::Function& f) {
    if (f.isDeclaration() || f.hasGC() || f.hasPersonalityFn() || f.hasPrefixData() || f.hasPrologueData() ||
        f.hasSection() || f.getVisibility() != llvm::GlobalValue::DefaultVisibility)
      return fail(__LINE__);
    type(f.getFunctionType());
    put<uint32_t>(f.getCallingConv());
    put<uint64_t>(f.getAlign() ? f.getAlign()->value() : 0);
    put<uint8_t>(static_cast<uint8_t>(f.getUnnamedAddr()));
    put<uint8_t>(static_cast<uint8_t>(f.getDLLStorageClass()));
    attributes(f.getAttributes());
    llvm::SmallVector<std::pair<unsigned, llvm::MDNode*>, 4> fmd;
    f.getAllMetadata(fmd);
    if (!fmd.empty()) return fail(__LINE__);
    local_.clear();
    mdNum_.clear();
    uint32_t n = 0;
    for (llvm::Argument& a : f.args()) local_[&a] = n++;
    for (llvm::BasicBlock& bb : f) {
      local_[&bb] = n++;
      for (llvm::Instruction& in : bb) local_[&in] = n++;
    }
    put<uint32_t>(n);
    llvm::SmallVector<llvm::StringRef, 32> kinds;
    f.getContext().getMDKindNames(kinds);
    llvm::SmallVector<std::pair<unsigned, llvm::MDNode*>, 4> md;
    for (llvm::BasicBlock& bb : f) {
      put<uint8_t>('B');
      for (llvm::Instruction& in : bb) {
        if (!instruction(in)) return fail(__LINE__);
        md.clear();
        in.getAllMetadataOtherThanDebugLoc(md);
        put<uint32_t>(static_cast<uint32_t>(md.size()));
        for (const auto& [kind, node] : md) {
          if (kind >= kinds.size()) return fail(__LINE__);
          str(kinds[kind]);
          metadata(node);
        }
        if (in.getDebugLoc()) return fail(__LINE__);
        if (!ok_) return fail(__LINE__);
      }
    }
    return ok_;
  }

  // An access's ordering and scope (the predefined scopes only: a named one's number is the context's).
  bool atomic(llvm::AtomicOrdering o, llvm::SyncScope::ID scope) {
    put<uint8_t>(static_cast<uint8_t>(o));
    if (o == llvm::AtomicOrdering::NotAtomic) return true;
    if (scope != llvm::SyncScope::System && scope != llvm::SyncScope::SingleThread) return fail(__LINE__);
    put<uint8_t>(static_cast<uint8_t>(scope));
    return true;
  }

  bool instruction(llvm::Instruction& in) {
    const unsigned op = in.getOpcode();
    put<uint32_t>(op);
    type(in.getType());
    put<uint32_t>(in.getRawSubclassOptionalData());  // nuw / nsw / exact / disjoint / nneg / samesign, fast-math, GEP flags
    put<uint32_t>(in.getNumOperands());
    for (const llvm::Use& u : in.operands()) value(u.get());
    using I = llvm::Instruction;
    if (llvm::Instruction::isBinaryOp(op) || llvm::Instruction::isCast(op) || llvm::Instruction::isUnaryOp(op)) return true;
    switch (op) {
      case I::Select:
      case I::Ret:
      case I::UncondBr:
      case I::CondBr:
      case I::Switch:
      case I::Unreachable:
      case I::Freeze:
      case I::ExtractElement:
      case I::InsertElement: return true;
      case I::ICmp:
      case I::FCmp: put<uint32_t>(llvm::cast<llvm::CmpInst>(in).getPredicate()); return true;
      case I::PHI:
        for (const llvm::BasicBlock* b : llvm::cast<llvm::PHINode>(in).blocks()) value(b);
        return true;
      case I::GetElementPtr: type(llvm::cast<llvm::GetElementPtrInst>(in).getSourceElementType()); return true;
      case I::Load: {
        auto& l = llvm::cast<llvm::LoadInst>(in);
        put<uint64_t>(l.getAlign().value());
        put<uint8_t>(l.isVolatile() ? 1 : 0);
        return atomic(l.getOrdering(), l.getSyncScopeID());  // (the curve / wavetable slots' acquire loads)
      }
      case I::Store: {
        auto& s = llvm::cast<llvm::StoreInst>(in);
        put<uint64_t>(s.getAlign().value());
        put<uint8_t>(s.isVolatile() ? 1 : 0);
        return atomic(s.getOrdering(), s.getSyncScopeID());
      }
      case I::Alloca: {
        auto& a = llvm::cast<llvm::AllocaInst>(in);
        type(a.getAllocatedType());
        put<uint64_t>(a.getAlign().value());
        put<uint8_t>(static_cast<uint8_t>((a.isUsedWithInAlloca() ? 1 : 0) | (a.isSwiftError() ? 2 : 0)));
        return true;
      }
      case I::Call: {
        auto& c = llvm::cast<llvm::CallInst>(in);
        if (c.hasOperandBundles() || c.isInlineAsm()) return fail(__LINE__);
        type(c.getFunctionType());
        put<uint32_t>(c.getCallingConv());
        put<uint8_t>(static_cast<uint8_t>(c.getTailCallKind()));
        attributes(c.getAttributes());
        return true;
      }
      case I::ShuffleVector: {
        llvm::ArrayRef<int> mask = llvm::cast<llvm::ShuffleVectorInst>(in).getShuffleMask();
        bytes(mask.data(), mask.size() * sizeof(int));
        return true;
      }
      case I::ExtractValue: {
        llvm::ArrayRef<unsigned> idx = llvm::cast<llvm::ExtractValueInst>(in).getIndices();
        bytes(idx.data(), idx.size() * sizeof(unsigned));
        return true;
      }
      case I::InsertValue: {
        llvm::ArrayRef<unsigned> idx = llvm::cast<llvm::InsertValueInst>(in).getIndices();
        bytes(idx.data(), idx.size() * sizeof(unsigned));
        return true;
      }
      default: return fail(__LINE__);  // (not generated: invoke, atomics, fences, landing pads, va_arg, …)
    }
  }

  std::vector<uint8_t>& out_;
  const std::function<bool(const llvm::Function*, Key&, uint32_t&)>& callee_;
  bool ok_ = true;
  llvm::DenseMap<const llvm::Function*, uint32_t> own_;
  llvm::DenseMap<const llvm::Value*, uint32_t> local_;
  llvm::DenseMap<const llvm::MDNode*, uint32_t> mdNum_;
  llvm::DenseMap<llvm::Type*, Key> types_;
  llvm::DenseMap<void*, Key> attrs_;
  llvm::DenseMap<const llvm::Constant*, Key> consts_;
};

}  // namespace

std::optional<Key> irKey(llvm::ArrayRef<llvm::Function*> fns,
                         const std::function<bool(const llvm::Function*, Key&, uint32_t&)>& callee, std::vector<uint8_t>& scratch,
                         uint32_t* failLine) {
  scratch.clear();
  static constexpr char kTag[] = "pq-ir-key-1";
  scratch.insert(scratch.end(), kTag, kTag + sizeof kTag);
  Hasher h(scratch, callee);
  if (!h.functions(fns)) {
    if (failLine != nullptr) *failLine = h.failLine;
    return std::nullopt;
  }
  return hashBytes(scratch.data(), scratch.size());
}

}  // namespace pq::jit::detail
