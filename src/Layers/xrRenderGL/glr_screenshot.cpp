#include "stdafx.h"

//#include "xr_effgamma.h"
#include "xrCore/Media/Image.hpp"
#include "xrEngine/xrImage_Resampler.h"
#include "Layers/xrRender/ResourceManager.h"

#include <gli/gli.hpp>

namespace xray::render::RENDER_NAMESPACE
{
using namespace XRay::Media;

namespace
{
constexpr u32 GAMESAVE_WIDTH = 1280;
constexpr u32 GAMESAVE_HEIGHT = 720;

void invalidate_save_preview(pcstr path)
{
    xr_string texture(path);
    const size_t separator = texture.find_last_of("\\/");
    if (separator != xr_string::npos)
        texture.erase(0, separator + 1);
    if (RImplementation.Resources->_TextureRegistered(texture.c_str()))
    {
        ref_texture cached;
        cached.create(texture.c_str());
        cached->Unload(); // Detach pending async reads before the next lazy reload.
    }
}
}

#define SM_FOR_SEND_WIDTH 640
#define SM_FOR_SEND_HEIGHT 480

// XXX: Provide full implementation
void CRender::Screenshot(ScreenshotMode mode /*= SM_NORMAL*/, pcstr name /*= nullptr*/)
{
    switch (mode)
    {
    case SM_NORMAL:
    {
        pcstr extension = "jpg";

        string64 time;
        string_path buf;
        xr_sprintf(buf, sizeof(buf), "ss_%s_%s_(%s).%s", Core.UserName, timestamp(time),
            g_pGameLevel ? g_pGameLevel->name().c_str() : "mainmenu", extension);

        IWriter* fs = FS.w_open("$screenshots$", buf);
        R_ASSERT(fs);

        xr_vector<u8> pixels;
        pixels.resize(Device.dwWidth * Device.dwHeight * 3);

        glReadPixels(0, 0, Device.dwWidth, Device.dwHeight, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());

        Image img{ Device.dwWidth, Device.dwHeight, pixels.data(), ImageDataFormat::RGB8 };
        if (!img.SaveJPEG(*fs, 100, true))
            Log("! Failed to make a screenshot.");

        FS.w_close(fs);
        break;
    }

    case SM_FOR_GAMESAVE:
    {
        const u32 units = _min(Device.dwWidth / 16, Device.dwHeight / 9);
        if (!units || !name)
            break;
        const u32 width = units * 16;
        const u32 height = units * 9;
        xr_vector<u32> captured(size_t(width) * height);

        // Read the full-quality final game target, independent of the currently
        // bound read framebuffer/PBO and of any UI screenshot miniature.
        GLint oldFramebuffer{}, oldReadBuffer{}, oldPackBuffer{}, oldAlignment{};
        GLint oldRowLength{}, oldSkipPixels{}, oldSkipRows{};
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldFramebuffer);
        glGetIntegerv(GL_READ_BUFFER, &oldReadBuffer);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &oldPackBuffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &oldAlignment);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &oldRowLength);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &oldSkipPixels);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &oldSkipRows);
        GLuint readFramebuffer{};
        glGenFramebuffers(1, &readFramebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFramebuffer);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Target->get_base_rt(), 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        const bool complete = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (complete)
            glReadPixels((Device.dwWidth - width) / 2, (Device.dwHeight - height) / 2,
                width, height, GL_BGRA, GL_UNSIGNED_BYTE, captured.data());
        const GLenum error = glGetError();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, oldFramebuffer);
        glReadBuffer(oldReadBuffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, oldPackBuffer);
        glPixelStorei(GL_PACK_ALIGNMENT, oldAlignment);
        glPixelStorei(GL_PACK_ROW_LENGTH, oldRowLength);
        glPixelStorei(GL_PACK_SKIP_PIXELS, oldSkipPixels);
        glPixelStorei(GL_PACK_SKIP_ROWS, oldSkipRows);
        glDeleteFramebuffers(1, &readFramebuffer);
        if (!complete || error != GL_NO_ERROR)
        {
            Msg("! Failed to capture save preview (OpenGL error 0x%x)", error);
            break;
        }

        xr_vector<u32> topDown(captured.size());
        for (u32 y = 0; y < height; ++y)
            std::copy_n(captured.data() + size_t(height - 1 - y) * width, width,
                topDown.data() + size_t(y) * width);
        gli::texture2d preview(gli::FORMAT_BGRA8_UNORM_PACK8,
            gli::texture2d::extent_type(GAMESAVE_WIDTH, GAMESAVE_HEIGHT), 1);
        imf_Process(preview.data<u32>(), GAMESAVE_WIDTH, GAMESAVE_HEIGHT,
            topDown.data(), width, height, imf_lanczos3);
        for (size_t i = 0; i < size_t(GAMESAVE_WIDTH) * GAMESAVE_HEIGHT; ++i)
            preview.data<u32>()[i] |= 0xff000000;
        // BGRA8 maps to a lossless legacy DDS, understood by both renderers.
        std::vector<char> saved;
        if (!gli::save_dds(preview, saved))
        {
            Msg("! Failed to encode save preview");
            break;
        }
        if (IWriter* fs = FS.w_open(name))
        {
            fs->w(saved.data(), saved.size());
            FS.w_close(fs);
            invalidate_save_preview(name);
        }
        else
            Msg("! Failed to write save preview: %s", name);
        break;
    }

    default:
        VERIFY(!"CRender::Screenshot. This screenshot type is not supported for OGL.");
    }
}
} // namespace xray::render::RENDER_NAMESPACE
