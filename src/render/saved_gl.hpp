#pragma once

// Around an upload of video frames (Video Mode, the opening video): moved here
// from Video Mode, unchanged (2026-12-25).

#include "render/gl_compat.hpp"

#include <Geode/Geode.hpp>
#include <Geode/cocos/platform/win32/CCGL.h>

namespace gucci {

    // GL state the upload touches, put back afterwards. cocos keeps its
    // own record of the bound texture and skips a bind it thinks is
    // already done, so leaving a different texture bound would draw the
    // next sprite with the video. A pixel-unpack buffer left bound by
    // anyone would make the upload read from it instead of our pixels.
    struct SavedGl {
        GLint activeTexture = GL_TEXTURE0;
        GLint texture = 0;
        GLint unpackBuffer = 0;
        GLint alignment = 4;
        GLint rowLength = 0;

        SavedGl() {
            glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
            glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
            if (unpackBuffer)
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
        ~SavedGl() {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
            glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
            if (unpackBuffer)
                glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)unpackBuffer);
            glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
            glActiveTexture((GLenum)activeTexture);
        }
    };

} // namespace gucci
