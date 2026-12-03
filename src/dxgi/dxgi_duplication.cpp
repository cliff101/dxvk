#include <winsock2.h>

#include <cstdlib>

#include "dxgi_adapter.h"
#include "dxgi_duplication.h"
#include "dxgi_output.h"

#include "../util/util_time.h"

namespace dxvk {

  static bool SendAll(SOCKET s, const void* data, size_t size) {
    auto ptr = reinterpret_cast<const char*>(data);

    while (size) {
      int n = send(s, ptr, int(size), 0);

      if (n <= 0)
        return false;

      ptr += n;
      size -= n;
    }

    return true;
  }


  static bool RecvAll(SOCKET s, void* data, size_t size) {
    auto ptr = reinterpret_cast<char*>(data);

    while (size) {
      int n = recv(s, ptr, int(size), 0);

      if (n <= 0)
        return false;

      ptr += n;
      size -= n;
    }

    return true;
  }


  DxgiOutputDuplication::DxgiOutputDuplication(
          DxgiOutput*               pOutput,
          ID3D11Device*             pDevice,
          ID3D11Texture2D*          pTexture,
          uintptr_t                 Socket,
          UINT                      Width,
          UINT                      Height)
  : m_output(pOutput), m_device(pDevice), m_texture(pTexture), m_socket(Socket) {
    m_desc.ModeDesc.Width       = Width;
    m_desc.ModeDesc.Height      = Height;
    m_desc.ModeDesc.RefreshRate = { 60, 1 };
    m_desc.ModeDesc.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
    m_desc.Rotation             = DXGI_MODE_ROTATION_IDENTITY;
    m_desc.DesktopImageInSystemMemory = FALSE;

    m_thread = dxvk::thread([this] { RunReceiver(); });
  }


  DxgiOutputDuplication::~DxgiOutputDuplication() {
    { std::lock_guard<dxvk::mutex> lock(m_mutex);
      m_stopped = true;
    }

    m_cond.notify_all();
    shutdown(SOCKET(m_socket), SD_BOTH);
    m_thread.join();

    closesocket(SOCKET(m_socket));
    WSACleanup();
  }


  HRESULT DxgiOutputDuplication::Create(
          DxgiOutput*               pOutput,
          IUnknown*                 pDevice,
          IDXGIOutputDuplication**  ppOutputDuplication) {
    std::string service = env::getEnvVar("WINLATOR_SCREEN_CAPTURE");
    size_t separator = service.find(':');

    if (separator == std::string::npos)
      return DXGI_ERROR_UNSUPPORTED;

    Com<ID3D11Device> device;

    if (FAILED(pDevice->QueryInterface(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))))
      return E_INVALIDARG;

    WSADATA wsaData;

    if (WSAStartup(MAKEWORD(2, 2), &wsaData))
      return DXGI_ERROR_UNSUPPORTED;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    sockaddr_in addr = { };
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(uint16_t(std::strtoul(service.c_str(), nullptr, 10)));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    std::string token = service.substr(separator + 1);
    uint32_t size[2] = { };
    BOOL noDelay = TRUE;

    if (s == INVALID_SOCKET
     || connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))
     || setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay))
     || !SendAll(s, token.data(), token.size())
     || !RecvAll(s, size, sizeof(size))
     || !size[0] || !size[1]) {
      Logger::err("DXGI: Failed to connect to the screen capture service");

      if (s != INVALID_SOCKET)
        closesocket(s);

      WSACleanup();
      return DXGI_ERROR_UNSUPPORTED;
    }

    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width          = size[0];
    desc.Height         = size[1];
    desc.MipLevels      = 1;
    desc.ArraySize      = 1;
    desc.Format         = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc     = { 1, 0 };
    desc.Usage          = D3D11_USAGE_DEFAULT;
    desc.BindFlags      = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    Com<ID3D11Texture2D> texture;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);

    if (FAILED(hr)) {
      closesocket(s);
      WSACleanup();
      return hr;
    }

    *ppOutputDuplication = ref(new DxgiOutputDuplication(pOutput, device.ptr(), texture.ptr(), uintptr_t(s), size[0], size[1]));
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown)
     || riid == __uuidof(IDXGIObject)
     || riid == __uuidof(IDXGIOutputDuplication)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(IDXGIOutputDuplication), riid)) {
      Logger::warn("DxgiOutputDuplication::QueryInterface: Unknown interface query");
      Logger::warn(str::format(riid));
    }

    return E_NOINTERFACE;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetParent(REFIID riid, void** ppParent) {
    return m_output->QueryInterface(riid, ppParent);
  }


  void STDMETHODCALLTYPE DxgiOutputDuplication::GetDesc(DXGI_OUTDUPL_DESC* pDesc) {
    if (pDesc)
      *pDesc = m_desc;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::AcquireNextFrame(
          UINT                      TimeoutInMilliseconds,
          DXGI_OUTDUPL_FRAME_INFO*  pFrameInfo,
          IDXGIResource**           ppDesktopResource) {
    InitReturnPtr(ppDesktopResource);

    if (!pFrameInfo || !ppDesktopResource)
      return DXGI_ERROR_INVALID_CALL;

    *pFrameInfo = DXGI_OUTDUPL_FRAME_INFO();

    if (m_acquired)
      return DXGI_ERROR_INVALID_CALL;

    std::unique_lock<dxvk::mutex> lock(m_mutex);
    auto deadline = dxvk::high_resolution_clock::now() + std::chrono::milliseconds(TimeoutInMilliseconds);

    while (!m_frameReady && !m_lost) {
      if (TimeoutInMilliseconds == INFINITE) {
        m_cond.wait(lock);
      } else {
        auto now = dxvk::high_resolution_clock::now();

        if (now >= deadline)
          return DXGI_ERROR_WAIT_TIMEOUT;

        m_cond.wait_for(lock, deadline - now);
      }
    }

    if (m_lost)
      return DXGI_ERROR_ACCESS_LOST;

    Com<ID3D11DeviceContext> context;
    Com<ID3D10Multithread> multithread;
    m_device->GetImmediateContext(&context);
    context->QueryInterface(__uuidof(ID3D10Multithread), reinterpret_cast<void**>(&multithread));

    if (multithread != nullptr)
      multithread->Enter();

    context->UpdateSubresource(m_texture.ptr(), 0, nullptr, m_pixels.data(), m_desc.ModeDesc.Width * 4, 0);

    if (multithread != nullptr)
      multithread->Leave();

    m_frameReady = false;
    m_acquired = true;
    lock.unlock();
    m_cond.notify_all();

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    pFrameInfo->LastPresentTime         = now;
    pFrameInfo->AccumulatedFrames       = 1;
    pFrameInfo->TotalMetadataBufferSize = sizeof(RECT);
    return m_texture->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(ppDesktopResource));
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFrameDirtyRects(
          UINT                      DirtyRectsBufferSize,
          RECT*                     pDirtyRectsBuffer,
          UINT*                     pDirtyRectsBufferSizeRequired) {
    if (!m_acquired || !pDirtyRectsBufferSizeRequired)
      return DXGI_ERROR_INVALID_CALL;

    *pDirtyRectsBufferSizeRequired = sizeof(RECT);

    if (DirtyRectsBufferSize < sizeof(RECT) || !pDirtyRectsBuffer)
      return DXGI_ERROR_MORE_DATA;

    pDirtyRectsBuffer[0] = { 0, 0, LONG(m_desc.ModeDesc.Width), LONG(m_desc.ModeDesc.Height) };
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFrameMoveRects(
          UINT                      MoveRectsBufferSize,
          DXGI_OUTDUPL_MOVE_RECT*   pMoveRectBuffer,
          UINT*                     pMoveRectsBufferSizeRequired) {
    if (!m_acquired || !pMoveRectsBufferSizeRequired)
      return DXGI_ERROR_INVALID_CALL;

    *pMoveRectsBufferSizeRequired = 0;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFramePointerShape(
          UINT                      PointerShapeBufferSize,
          void*                     pPointerShapeBuffer,
          UINT*                     pPointerShapeBufferSizeRequired,
          DXGI_OUTDUPL_POINTER_SHAPE_INFO* pPointerShapeInfo) {
    if (!m_acquired || !pPointerShapeBufferSizeRequired || !pPointerShapeInfo)
      return DXGI_ERROR_INVALID_CALL;

    *pPointerShapeBufferSizeRequired = 0;
    *pPointerShapeInfo = DXGI_OUTDUPL_POINTER_SHAPE_INFO();
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::MapDesktopSurface(
          DXGI_MAPPED_RECT*         pLockedRect) {
    return DXGI_ERROR_UNSUPPORTED;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::UnMapDesktopSurface() {
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::ReleaseFrame() {
    if (!m_acquired)
      return DXGI_ERROR_INVALID_CALL;

    m_acquired = false;
    return S_OK;
  }


  void DxgiOutputDuplication::RunReceiver() {
    env::setThreadName("dxvk-duplication");

    SOCKET s = SOCKET(m_socket);
    size_t frameSize = size_t(m_desc.ModeDesc.Width) * m_desc.ModeDesc.Height * 4;
    std::vector<uint8_t> pixels(frameSize);
    uint32_t frameId = 0;

    while (true) {
      { std::unique_lock<dxvk::mutex> lock(m_mutex);
        m_cond.wait(lock, [this] { return m_stopped || !m_frameReady; });

        if (m_stopped)
          return;
      }

      uint32_t header[4];

      if (!SendAll(s, &frameId, sizeof(frameId))
       || !RecvAll(s, header, sizeof(header))
       || header[1] != m_desc.ModeDesc.Width
       || header[2] != m_desc.ModeDesc.Height
       || !RecvAll(s, pixels.data(), frameSize))
        break;

      frameId = header[0];

      { std::lock_guard<dxvk::mutex> lock(m_mutex);
        m_pixels.swap(pixels);
        pixels.resize(frameSize);
        m_frameReady = true;
      }

      m_cond.notify_all();
    }

    { std::lock_guard<dxvk::mutex> lock(m_mutex);
      m_lost = true;
    }

    m_cond.notify_all();
  }

}
