// Parts of gfxstream that the decoders name but tiramidroid does not use: tracing, snapshots, DMA.
// SPDX-License-Identifier: Apache-2.0
#include "gfxstream/Tracing.h"
#include "gfxstream/host/dma_device.h"
#include "gl_snapshot.h"
namespace gfxstream {
namespace base { void beginTrace(const char*) {} void endTrace() {} }
namespace host {
static void* noDma(uint64_t) { return nullptr; }
gfxstream_dma_get_host_addr_t g_gfxstream_dma_get_host_addr = noDma;
namespace gl { namespace snapshot {
GLuint GLSnapshotState::createShader(GLuint s, GLenum) { return s; }
void GLSnapshotState::genBuffers(GLsizei, GLuint*) {}
GLuint GLSnapshotState::getProgramName(GLuint n) { return n; }
void GLSnapshotState::shaderString(GLuint, const GLchar*) {}
}}}}
