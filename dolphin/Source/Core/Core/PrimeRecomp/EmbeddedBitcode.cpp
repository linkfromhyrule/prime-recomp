// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the instruction semantics (runner/ir_ops.cpp as LLVM bitcode) inside the app's library, so the two
// always come from the same build: they share the layout of ppc::Rt. CMake compiles PHR_BC_FILE (Core/CMakeLists.txt).
#include <cstddef>

#pragma clang diagnostic ignored "-Wc23-extensions"

extern "C" {
extern const unsigned char phr_ir_ops_bc[];
extern const size_t phr_ir_ops_bc_size;
alignas(16) const unsigned char phr_ir_ops_bc[] = {
#embed PHR_BC_FILE
};
const size_t phr_ir_ops_bc_size = sizeof(phr_ir_ops_bc);
}
