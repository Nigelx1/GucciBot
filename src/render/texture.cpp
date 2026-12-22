#include "core/platform.hpp"
#include "texture.hpp"
#include "renderer.hpp"

#include <Geode/cocos/platform/win32/CCGL.h>

#include <Geode/Geode.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include "colorspace/yuv420p.hpp"

#ifdef SILICATE_PROTECT
#include "VMProtect/VMProtectSDK.h"
#endif

namespace gucci {

    using namespace cocos2d;

    static void silentChangeSize(CCSize size, float, float) {
        auto director = CCDirector::sharedDirector();
        auto view = CCEGLView::sharedOpenGLView();
        view->CCEGLViewProtocol::setFrameSize(size.width, size.height);
        director->updateScreenScale(size);
        director->setViewport();
        director->setProjection(kCCDirectorProjection2D);
        glViewport(0, 0, size.width, size.height);
    }

#if GB_DESKTOP_GL
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
    // GucciBot (2026-12-21): what drawing the scene left set in GL. cocos2d
    // keeps its own note of the shader, the textures, the vertex array and the
    // blending it set last, and skips setting one it has down as set already.
    // The passes in issue() change them without telling it, and issue() used to
    // end on no shader at all: when the next frame's first sprite needed the
    // shader the last one had used, it was drawn with none. That turns it into
    // a plain white block from the middle of the video to its top right corner
    // (Bread, 12-17), with the background gone.
    struct SceneState {
        int program = 0, unit = GL_TEXTURE0, texture[2] = {}, vertexArray = 0, pack = 4, unpack = 4;
        bool blend = true;

        void read() {
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray);
            glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
            for (int i = 0; i < 2; i++) {  // the two units issue() binds
                glActiveTexture(GL_TEXTURE0 + i);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture[i]);
            }
            glActiveTexture(unit);
            blend = glIsEnabled(GL_BLEND) == GL_TRUE;
        }

        void putBack() const {
            glUseProgram(program);
            glBindVertexArray(vertexArray);
            glPixelStorei(GL_PACK_ALIGNMENT, pack);
            glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
            for (int i = 0; i < 2; i++) {
                glActiveTexture(GL_TEXTURE0 + i);
                glBindTexture(GL_TEXTURE_2D, texture[i]);
            }
            glActiveTexture(unit);
            if (blend)
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
        }
    };
#endif

    void SLRenderTexture::init(std::unique_ptr<Colorspace> colorspace) {
#if GB_DESKTOP_GL
#ifdef SILICATE_PROTECT
        VMProtectBegin("SLRenderTexture::init");
#endif

        m_colorspace = std::move(colorspace);
        m_colorspace->m_alignedWidth = m_alignedWidth;
        m_colorspace->m_alignedHeight = m_alignedHeight;

        m_passes = this->m_colorspace->getPasses();

        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_old_fbo);

        for (auto& pass : m_passes) {
            pass.initialize();
        }

        // A page of spare room after the frame. The RGB formats (rgb24, rgb0)
        // hand the encoder this mapped buffer as the frame itself, and x264
        // reads a few bytes past the last pixel of packed RGB. At 8K rgb24 the
        // frame is exactly 24,300 pages, so the buffer ended on a page and
        // that read crashed the game on the first frame (Nigel, 2026-11-25:
        // avcodec_send_frame, an access violation at the next page). The YUV
        // formats copy into FFmpeg's own padded frame and never read here.
        constexpr size_t kReadSlack = 4096;
        glGenBuffers(RING_SIZE, m_pbo);
        for (int i = 0; i < RING_SIZE; i++) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[i]);
            glBufferData(GL_PIXEL_PACK_BUFFER, m_colorspace->getBufferSize() + kReadSlack, nullptr,
                         GL_STREAM_READ);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        m_issued = 0;
        m_mapped = 0;
        for (int i = 0; i < RING_SIZE; i++) {
            m_fence[i] = nullptr;
            m_slotData[i] = nullptr;
            m_slotMapped[i] = false;
        }

        float vertices[] = {-1.0f,
                            -1.0f,
                            0.0f,
                            0.0f,
                            1.0f,
                            -1.0f,
                            1.0f,
                            0.0f,
                            1.0f,
                            1.0f,
                            1.0f,
                            1.0f,
                            -1.0f,
                            1.0f,
                            0.0f,
                            1.0f};

        glGenVertexArrays(1, &m_quadVAO);
        glBindVertexArray(m_quadVAO);

        glGenBuffers(1, &m_quadVBO);
        glBindBuffer(GL_ARRAY_BUFFER, m_quadVBO);

        glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);

        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(0);

        glVertexAttribPointer(
            1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float)));
        glEnableVertexAttribArray(1);

        glBindVertexArray(0);

        // Leave GL as cocos2d expects it. Its sprites draw from arrays in
        // memory, so a vertex buffer left bound here turned the next sprite's
        // vertices into offsets into the quad's buffer: with "Start from the
        // beginning" this setup runs mid-frame right before frame 0 is taken,
        // and the background (the first sprite drawn) came out black (test
        // copy 2026-11-20: frame 0 black, frame 1 right; "Render the next
        // level I open" sets up during the level's loading, so other drawing
        // put the binding back first). The texture goes through cocos2d's
        // bind, so its cache of what's bound stays true.
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        ccGLBindTexture2D(0);
        glBindFramebuffer(GL_FRAMEBUFFER, m_old_fbo);

#ifdef SILICATE_PROTECT
        VMProtectEnd();
#endif
#else
        m_colorspace = std::move(colorspace);
#endif
    }

    // Starts a readback into the next ring slot and drops a fence. Does not
    // map: mapping here is what stalled the GL thread on the GPU every frame.
    // tryHarvest picks the data up once the fence says it has landed.
    void SLRenderTexture::issue(float fadeThreshold) {
#if GB_DESKTOP_GL
        (void)fadeThreshold;  // read by the shaders via SLRenderer::m_fadeThreshold
        int const slot = (int)(m_issued % RING_SIZE);

        // Reclaim the slot we are about to overwrite.
        if (m_slotMapped[slot]) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[slot]);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            m_slotMapped[slot] = false;
            m_slotData[slot] = nullptr;
        }
        if (m_fence[slot]) {
            glDeleteSync(static_cast<GLsync>(m_fence[slot]));
            m_fence[slot] = nullptr;
        }

        auto director = cocos2d::CCDirector::sharedDirector();

        CCSize size = director->getOpenGLView()->getFrameSize();
        m_width = size.width;
        m_height = size.height;

        SceneState scene;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[m_issued % RING_SIZE]);

        for (size_t i = 0; i < m_passes.size(); ++i) {
            auto& pass = m_passes[i];
            glBindFramebuffer(GL_FRAMEBUFFER, pass.m_fbo);
            glViewport(0, 0, pass.m_width, pass.m_height);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

            if (i == 0) {
                silentChangeSize(
                    cocos2d::CCSize(pass.m_width, pass.m_height), m_widthOffset, m_heightOffset);

                CCDirector::get()->m_pRunningScene->visit();
                scene.read();
            } else {
                glDisable(GL_BLEND);
            }

            if (pass.m_vertexShader && pass.m_fragmentShader) {
                glUseProgram(pass.m_program);

                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, m_passes[pass.m_sourceTex].m_tex);

                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, pass.m_tex);

                glUniform1i(glGetUniformLocation(pass.m_program, "u_texture"), 1);
                glUniform1f(glGetUniformLocation(pass.m_program, "u_fade"),
                            SLRenderer::get()->m_fadeThreshold);
                glUniform2f(glGetUniformLocation(pass.m_program, "u_texelSize"),
                            1.0f / pass.m_width,
                            1.0f / pass.m_height);

                glBindVertexArray(m_quadVAO);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                glBindVertexArray(0);
            }

            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

            pass.m_readPixels(0, 0);
        }

        m_fence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        m_issued++;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

        silentChangeSize(cocos2d::CCSize(m_width, m_height), 0, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, m_old_fbo);
        scene.putBack();
#else
        (void)fadeThreshold;
#endif
    }

    // Maps the oldest outstanding slot, but only once its fence reports the
    // copy is done -- so the map itself never waits. With block=true it will
    // wait up to a second, which is what the end-of-render drain uses.
    SLRenderTexture::Harvest SLRenderTexture::tryHarvest(uint8_t** outData, bool block) {
#if GB_DESKTOP_GL
        if (m_mapped >= m_issued)
            return Harvest::Pending;

        int const slot = (int)(m_mapped % RING_SIZE);
        auto fence = static_cast<GLsync>(m_fence[slot]);
#if defined(GEODE_IS_MACOS)
        // No fence for an issued slot: glFenceSync gave none (an OpenGL 2.1
        // driver without sync objects). Left waiting for one, no frame would
        // ever be written; the slot is mapped straight away instead, and
        // glMapBuffer itself waits for the copy to land (slower, not wrong).
        if (!fence) {
            static bool s_said = false;
            if (!s_said) {
                s_said = true;
                geode::log::warn("[GucciBot] No GL fence for render readbacks here: mapping each one directly");
            }
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[slot]);
            auto* data = static_cast<uint8_t*>(glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY));
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            m_mapped++;
            if (!data) {
                geode::log::error("[GucciBot] failed to map readback buffer: {}", glGetError());
                return Harvest::Lost;
            }
            m_slotData[slot] = data;
            m_slotMapped[slot] = true;
            *outData = data;
            return Harvest::Ready;
        }
#endif
        if (!fence)
            return Harvest::Pending;

        GLbitfield const flags = block ? GL_SYNC_FLUSH_COMMANDS_BIT : 0;
        GLuint64 const timeout = block ? 1'000'000'000ull : 0;
        GLenum const status = glClientWaitSync(fence, flags, timeout);
        if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
            return Harvest::Pending;  // still in flight

        glDeleteSync(fence);
        m_fence[slot] = nullptr;

        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[slot]);
        auto* pixelData = static_cast<uint8_t*>(glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

        if (!pixelData) {
            geode::log::error("[GucciBot] failed to map readback buffer: {}", glGetError());
            m_mapped++;
            return Harvest::Lost;
        }

        m_slotData[slot] = pixelData;
        m_slotMapped[slot] = true;
        *outData = pixelData;
        m_mapped++;
        return Harvest::Ready;
#else
        (void)outData;
        (void)block;
        return Harvest::Pending;
#endif
    }

    void SLRenderTexture::releaseSlot() {
#if GB_DESKTOP_GL
        for (int i = 0; i < RING_SIZE; i++) {
            if (!m_slotMapped[i])
                continue;
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[i]);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            m_slotMapped[i] = false;
            m_slotData[i] = nullptr;
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
#else

#endif
    }

    void SLRenderTexture::displayPreview() {
#if GB_DESKTOP_GL
        CCSize size = CCDirector::sharedDirector()->getOpenGLView()->getFrameSize();

        int blend;
        glGetIntegerv(GL_BLEND, &blend);

        glDisable(GL_BLEND);

        glClearColor(0, 0, 0, 1);

        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_passes[0].m_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_old_fbo);

        glBlitFramebuffer(m_widthOffset,
                          m_heightOffset,
                          m_alignedWidth,
                          m_alignedHeight,
                          0,
                          0,
                          size.width,
                          size.height,
                          GL_COLOR_BUFFER_BIT,
                          GL_NEAREST);

        if (blend) {
            glEnable(GL_BLEND);
        }
        // Reads come from the window again too, not from the video's frame.
        glBindFramebuffer(GL_FRAMEBUFFER, m_old_fbo);
#else

#endif
    }

    void SLRenderTexture::destroy() {
#if GB_DESKTOP_GL
        // Each pass's shader program, framebuffer and texture: nothing called
        // RenderPass::destroy, so every render left them behind. The next
        // render's init makes new ones from its colorspace. (This used to
        // delete m_tex, m_fbo and m_program of its own, which nothing ever
        // created.) Runs on the GL thread once recording has stopped, so
        // issue() and displayPreview() no longer read the passes.
        for (auto& pass : m_passes)
            pass.destroy();
        m_passes.clear();
        for (int i = 0; i < RING_SIZE; i++) {
            if (m_fence[i]) {
                glDeleteSync(static_cast<GLsync>(m_fence[i]));
                m_fence[i] = nullptr;
            }
        }
        glDeleteBuffers(RING_SIZE, m_pbo);
        glDeleteVertexArrays(1, &m_quadVAO);
        glDeleteBuffers(1, &m_quadVBO);

        glBindFramebuffer(GL_FRAMEBUFFER, m_old_fbo);
#else

#endif
    }

} // namespace gucci
