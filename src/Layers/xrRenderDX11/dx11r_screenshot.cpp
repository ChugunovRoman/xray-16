#include "stdafx.h"

//#include "xr_effgamma.h"

#include "xrCore/Media/Image.hpp"
#include "xrEngine/xrImage_Resampler.h"
#include "Layers/xrRender/ResourceManager.h"

#include <DirectXTex.h>
#include <wincodec.h>

namespace xray::render::RENDER_NAMESPACE
{
namespace
{
constexpr size_t GAMESAVE_WIDTH = 1280;
constexpr size_t GAMESAVE_HEIGHT = 720;

HRESULT prepare_save_preview(const DirectX::Image& source, DirectX::ScratchImage& output)
{
    // Crop the actual framebuffer before its only resize. Integer 16:9 dimensions
    // preserve geometry on 4:3 and ultrawide displays as well as native 16:9.
    const size_t units = _min(source.width / 16, source.height / 9);
    if (!units)
        return E_INVALIDARG;
    const size_t width = units * 16;
    const size_t height = units * 9;
    DirectX::ScratchImage cropped;
    auto hr = cropped.Initialize2D(source.format, width, height, 1, 1);
    if (FAILED(hr))
        return hr;
    hr = DirectX::CopyRectangle(source,
        DirectX::Rect((source.width - width) / 2, (source.height - height) / 2, width, height),
        *cropped.GetImage(0, 0, 0), DirectX::TEX_FILTER_DEFAULT, 0, 0);
    if (FAILED(hr))
        return hr;
    DirectX::ScratchImage resized;
    hr = DirectX::Resize(*cropped.GetImage(0, 0, 0), GAMESAVE_WIDTH, GAMESAVE_HEIGHT,
        DirectX::TEX_FILTER_FANT, resized);
    if (FAILED(hr))
        return hr;
    // Lossless legacy DDS has no BC1 blocks, DX10-only formats or lower mips.
    if (resized.GetMetadata().format == DXGI_FORMAT_B8G8R8A8_UNORM)
        output = std::move(resized);
    else
    {
        hr = DirectX::Convert(*resized.GetImage(0, 0, 0), DXGI_FORMAT_B8G8R8A8_UNORM,
            DirectX::TEX_FILTER_DEFAULT, 0.f, output);
        if (FAILED(hr))
            return hr;
    }
    const auto* pixels = output.GetImage(0, 0, 0);
    for (size_t y = 0; y < pixels->height; ++y)
        for (size_t x = 0; x < pixels->width; ++x)
            pixels->pixels[y * pixels->rowPitch + x * 4 + 3] = 255;
    return S_OK;
}

void invalidate_save_preview(pcstr path)
{
    xr_string texture(path);
    const size_t separator = texture.find_last_of("\\/");
    if (separator != xr_string::npos)
        texture.erase(0, separator + 1);
    // Rewritten quick/autosaves may still be held by another cached dialog.
    // Do not create or load a texture that has never been displayed.
    if (RImplementation.Resources->_TextureRegistered(texture.c_str()))
    {
        ref_texture cached;
        cached.create(texture.c_str());
        cached->Unload(); // Also synchronizes and detaches pending async loads.
    }
}
}

void CRender::Screenshot(ScreenshotMode mode /*= SM_NORMAL*/, pcstr name /*= nullptr*/)
{
    ID3DResource* pSrcTexture;
    Target->get_base_rt()->GetResource(&pSrcTexture);

    if (!pSrcTexture)
    {
        Log("! Failed to make a screenshot: couldn't obtain base RT resource");
        return;
    }

    // Load source texture
    DirectX::ScratchImage image;
    if (FAILED(CaptureTexture(HW.pDevice, HW.get_context(CHW::IMM_CTX_ID), pSrcTexture, image)))
    {
        Log("! Failed to make a screenshot: couldn't capture texture");
        _RELEASE(pSrcTexture);
        return;
    }

    // Save
    switch (mode)
    {
    case IRender::SM_FOR_GAMESAVE:
    {
        DirectX::ScratchImage preview;
        auto hr = prepare_save_preview(*image.GetImage(0, 0, 0), preview);
        if (FAILED(hr))
        {
            Msg("! Failed to prepare save preview: 0x%08x", u32(hr));
            break;
        }

        // save (logical & physical)
        DirectX::Blob saved;
        hr = SaveToDDSMemory(*preview.GetImage(0, 0, 0), DirectX::DDS_FLAGS_FORCE_DX9_LEGACY, saved);
        if (FAILED(hr))
        {
            Msg("! Failed to encode save preview: 0x%08x", u32(hr));
            break;
        }

        if (IWriter* fs = FS.w_open(name))
        {
            fs->w(saved.GetBufferPointer(), saved.GetBufferSize());
            FS.w_close(fs);
            invalidate_save_preview(name);
        }
        else
            Msg("! Failed to write save preview: %s", name);
        break;
    }
    case IRender::SM_NORMAL:
    {
        string64 t_stemp;
        string_path buf;
        xr_sprintf(buf, "ss_%s_%s_(%s).jpg", Core.UserName, timestamp(t_stemp), g_pGameLevel ? g_pGameLevel->name().c_str() : "mainmenu");

        DirectX::Blob saved;
        auto hr = SaveToWICMemory(*image.GetImage(0, 0, 0), DirectX::WIC_FLAGS_NONE, GUID_ContainerFormatJpeg, saved);
        if (SUCCEEDED(hr))
        {
            if (IWriter* fs = FS.w_open("$screenshots$", buf))
            {
                fs->w(saved.GetBufferPointer(), saved.GetBufferSize());
                FS.w_close(fs);
            }
        }

        // hq
        if (strstr(Core.Params, "-ss_tga"))
        {
            xr_sprintf(buf, "ssq_%s_%s_(%s).tga", Core.UserName, timestamp(t_stemp), g_pGameLevel ? g_pGameLevel->name().c_str() : "mainmenu");

            hr = SaveToTGAMemory(*image.GetImage(0, 0, 0), saved);
            if (FAILED(hr))
                goto _end_;

            if (IWriter* fs = FS.w_open("$screenshots$", buf))
            {
                fs->w(saved.GetBufferPointer(), saved.GetBufferSize());
                FS.w_close(fs);
            }
        }
        break;
    }
    case IRender::SM_FOR_LEVELMAP:
    case IRender::SM_FOR_CUBEMAP:
    {
        string_path buf;
        VERIFY(name);
        strconcat(sizeof(buf), buf, name, ".tga");

        ID3DTexture2D* pTex = Target->t_ss_async;
        HW.get_context(CHW::IMM_CTX_ID)->CopyResource(pTex, pSrcTexture);

        D3D_MAPPED_TEXTURE2D MappedData;
        HW.get_context(CHW::IMM_CTX_ID)->Map(pTex, 0, D3D_MAP_READ, 0, &MappedData);
        // Swap r and b, but don't kill alpha
        {
            u32* pPixel = (u32*)MappedData.pData;
            u32* pEnd = pPixel + (Device.dwWidth * Device.dwHeight);

            for (; pPixel != pEnd; pPixel++)
            {
                u32 p = *pPixel;
                *pPixel = color_argb(color_get_A(p), color_get_B(p), color_get_G(p), color_get_R(p));
            }
        }
        // save
        u32* data = (u32*)xr_malloc(Device.dwHeight * Device.dwHeight * 4);
        imf_Process(data, Device.dwHeight, Device.dwHeight, (u32*)MappedData.pData, Device.dwWidth, Device.dwHeight, imf_lanczos3);
        HW.get_context(CHW::IMM_CTX_ID)->Unmap(pTex, 0);

        if (IWriter* fs = FS.w_open("$screenshots$", buf))
        {
            XRay::Media::Image img{ Device.dwHeight, Device.dwHeight, data, XRay::Media::ImageDataFormat::RGBA8 };
            img.SaveTGA(*fs, true);
            FS.w_close(fs);
        }
        xr_free(data);
        break;
    }
    } // switch (mode)

_end_:
    _RELEASE(pSrcTexture);
}
} // namespace xray::render::RENDER_NAMESPACE
