#include <doctest/doctest.h>

#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>

#include <cstdlib>
#include <memory>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// Proves the prebuilt LLVM links into an MSVC /MT binary and that ORC can JIT and run native code.
TEST_CASE("llvm: ORC LLJIT compiles and runs float a*a+b") {
  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();
  MESSAGE("LLVM host CPU: " << llvm::sys::getHostCPUName().str());

  auto jitOrErr = llvm::orc::LLJITBuilder().create();
  if (!jitOrErr) {
    FAIL(llvm::toString(jitOrErr.takeError()));
  }
  auto jit = std::move(*jitOrErr);

  auto ctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>("pq_smoke", *ctx);
  auto* f32 = llvm::Type::getFloatTy(*ctx);
  auto* fnTy = llvm::FunctionType::get(f32, {f32, f32}, false);
  auto* fn = llvm::Function::Create(fnTy, llvm::Function::ExternalLinkage, "pq_smoke_mad", mod.get());
  llvm::IRBuilder<> b(llvm::BasicBlock::Create(*ctx, "entry", fn));
  auto arg = fn->arg_begin();
  llvm::Value* a = &*arg++;
  llvm::Value* c = &*arg;
  b.CreateRet(b.CreateFAdd(b.CreateFMul(a, a), c));
  REQUIRE_FALSE(llvm::verifyFunction(*fn, &llvm::errs()));

  if (auto err = jit->addIRModule(llvm::orc::ThreadSafeModule(std::move(mod), std::move(ctx)))) {
    FAIL(llvm::toString(std::move(err)));
  }
  auto symOrErr = jit->lookup("pq_smoke_mad");
  if (!symOrErr) {
    FAIL(llvm::toString(symOrErr.takeError()));
  }
  auto* fp = symOrErr->toPtr<float (*)(float, float)>();
  CHECK(fp(3.0f, 1.0f) == 10.0f);
  CHECK(fp(-2.0f, 0.5f) == 4.5f);
}

// MA.1 (cmake/PqLLVM.cmake): the prebuilt LLVMSupport.lib brings an allocator of its own, which must not become malloc.
TEST_CASE("llvm: malloc and new take their memory from the process heap, not from LLVM's allocator") {
  for (const size_t bytes : {size_t{24}, size_t{3000}, size_t{200'000}, size_t{5'000'000}}) {
    CAPTURE(bytes);
    void* p = std::malloc(bytes);
    REQUIRE(p != nullptr);
    CHECK(HeapValidate(GetProcessHeap(), 0, p));
    std::free(p);
    const auto q = std::make_unique<char[]>(bytes);
    CHECK(HeapValidate(GetProcessHeap(), 0, q.get()));
  }
}
