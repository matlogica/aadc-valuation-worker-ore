#pragma once
// =============================================================================
// aadcng-compat/aadc/computeblocks/KernelRunner.hpp
// -----------------------------------------------------------------------------
// NG PORT SHIM for the AADC 1.x `aadc::KernelRunner`.
//
// In 1.x, KernelRunner owned a workspace pointer and exposed it as `runner.ws`;
// its `forward()` / `reverse()` were no-args and walked the whole tape.
//
// aadc-ng issue #332 REMOVED KernelRunner entirely: `AADCFunctions::forward(ws)`
// / `reverse(ws)` are THE canonical drive. They are ComputeBlock-aware — they
// walk the tape-owned block tree, so SPECIALIZED blocks (Newton, Brent, LM)
// still dispatch their strategy — and the per-block scratch that the runner
// used to own now lives on the WORKSPACE.
//
// This shim keeps the 1.x `runner.ws` / `runner.forward()` idiom so the call
// sites in this repo's tests and in ORE's aadc tests compile unedited.
//
// Thread-safety: one runner — really, one WORKSPACE — per replay thread. Since
// the per-block scratch moved onto the workspace (#332), N threads may replay
// one kernel through N workspaces with no shared mutable state. Share the
// kernel freely; give each worker its own runner.
// =============================================================================

#include <ql/types.hpp>
#include <aadcNG/aadcNG.h>
#include <memory>

namespace aadc {

class KernelRunner {
public:
    // aadc-ng issue #332: AADCFunctions is no longer a template (recording does
    // not depend on workspace layout). The workspace takes a backend
    // DESCRIPTOR rather than an element type, and AADCScalarF64 is what
    // createWorkSpace() hands back.
    using Kernel    = ::aadcNG::AADCFunctions;
    using WorkSpace = ::aadcNG::AADCWorkSpace<::aadcNG::AADCScalarF64>;

    std::shared_ptr<WorkSpace> ws;

    KernelRunner(std::shared_ptr<Kernel> kernel,
                 std::shared_ptr<WorkSpace> workspace) noexcept
        : ws(std::move(workspace))
        , m_kernel(std::move(kernel))
    {}

    void forward() { m_kernel->forward(*ws); }
    void reverse() { m_kernel->reverse(*ws); }

private:
    std::shared_ptr<Kernel> m_kernel;
};

} // namespace aadc
