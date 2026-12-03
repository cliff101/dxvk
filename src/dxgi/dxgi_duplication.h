#pragma once

#include <vector>

#include <d3d10.h>
#include <d3d11.h>

#include "dxgi_object.h"

#include "../util/thread.h"

namespace dxvk {

  class DxgiOutput;

  /**
   * \brief Output duplication
   *
   * Receives desktop images from the screen capture
   * service named in WINLATOR_SCREEN_CAPTURE.
   */
  class DxgiOutputDuplication : public DxgiObject<IDXGIOutputDuplication> {

  public:

    DxgiOutputDuplication(
            DxgiOutput*               pOutput,
            ID3D11Device*             pDevice,
            ID3D11Texture2D*          pTexture,
            uintptr_t                 Socket,
            UINT                      Width,
            UINT                      Height);

    ~DxgiOutputDuplication();

    static HRESULT Create(
            DxgiOutput*               pOutput,
            IUnknown*                 pDevice,
            IDXGIOutputDuplication**  ppOutputDuplication);

    HRESULT STDMETHODCALLTYPE QueryInterface(
            REFIID                    riid,
            void**                    ppvObject) final;

    HRESULT STDMETHODCALLTYPE GetParent(
            REFIID                    riid,
            void**                    ppParent) final;

    void STDMETHODCALLTYPE GetDesc(
            DXGI_OUTDUPL_DESC*        pDesc) final;

    HRESULT STDMETHODCALLTYPE AcquireNextFrame(
            UINT                      TimeoutInMilliseconds,
            DXGI_OUTDUPL_FRAME_INFO*  pFrameInfo,
            IDXGIResource**           ppDesktopResource) final;

    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(
            UINT                      DirtyRectsBufferSize,
            RECT*                     pDirtyRectsBuffer,
            UINT*                     pDirtyRectsBufferSizeRequired) final;

    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(
            UINT                      MoveRectsBufferSize,
            DXGI_OUTDUPL_MOVE_RECT*   pMoveRectBuffer,
            UINT*                     pMoveRectsBufferSizeRequired) final;

    HRESULT STDMETHODCALLTYPE GetFramePointerShape(
            UINT                      PointerShapeBufferSize,
            void*                     pPointerShapeBuffer,
            UINT*                     pPointerShapeBufferSizeRequired,
            DXGI_OUTDUPL_POINTER_SHAPE_INFO* pPointerShapeInfo) final;

    HRESULT STDMETHODCALLTYPE MapDesktopSurface(
            DXGI_MAPPED_RECT*         pLockedRect) final;

    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() final;

    HRESULT STDMETHODCALLTYPE ReleaseFrame() final;

  private:

    Com<DxgiOutput>         m_output;
    Com<ID3D11Device>       m_device;
    Com<ID3D11Texture2D>    m_texture;

    uintptr_t               m_socket;
    DXGI_OUTDUPL_DESC       m_desc = { };

    dxvk::mutex             m_mutex;
    dxvk::condition_variable m_cond;
    dxvk::thread            m_thread;

    std::vector<uint8_t>    m_pixels;
    bool                    m_acquired   = false;
    bool                    m_frameReady = false;
    bool                    m_lost       = false;
    bool                    m_stopped    = false;

    void RunReceiver();

  };

}
