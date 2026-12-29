unsigned D3D12Backend::RequestedSamples() const {
    return up_failed_ ? 1 : app::video::RasterSamples(app::Get());
}

void D3D12Backend::RasterTarget(Target& t) {
    auto state = t.depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (t.ms) {
        Transition(t.ms.Get(), t.ms_state, state);
        t.ms_dirty = true;
    } else {
        Transition(t.res.Get(), t.state, state);
    }
}

void D3D12Backend::ResolveColour(Target& t, ID3D12Resource* to, D3D12_RESOURCE_STATES& state) {
    bound_rt_ = bound_ds_ = nullptr;
    cl_->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    Transition(t.ms.Get(), t.ms_state, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    Transition(to, state, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    cl_->ResolveSubresource(to, 0, t.ms.Get(), 0, t.fmt);
}

// Keep multisample data alive across guest feedback reads, copies and interpolated frames.
void D3D12Backend::ResolveSamples(Target& t) {
    if (!t.ms_dirty) return;
    if (!t.depth) {
        ResolveColour(t, t.res.Get(), t.state);
    } else {
        bound_rt_ = bound_ds_ = nullptr;
        cl_->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        // Only needed if the guest samples depth. D24S8 cannot use a color resolve.
        auto pso = EnsureDepthCopyPipeline(1, true);
        if (!pso) { up_failed_ = true; return; }
        Transition(t.ms.Get(), t.ms_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        auto dh = Cpu(dsv_heap_.Get(), t.resolve_view, dsv_inc_);
        cl_->OMSetRenderTargets(0, nullptr, FALSE, &dh);
        SetFullViewport(t.w, t.h);
        auto slot = AllocViewTable(1);
        D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        dev_->CreateShaderResourceView(t.ms.Get(), &sv, Cpu(srv_heap_.Get(), slot, srv_inc_));
        DrawFullScreen(pso, Upload(256, 256).gpu, slot);
    }
    t.ms_dirty = false;
    LOG_FIRST(3, "AA: resolved %ux MSAA %ux%u", t.samples, t.w, t.h);
}

bool D3D12Backend::ApplySmaa(Target& t) {
    // Use the existing BGRA uploader. Store the reference tables in the red and green channels.
    auto lookup = [&](const unsigned char* bytes, unsigned w, unsigned h, unsigned channels) {
        std::vector<uint8_t> pixels(w * h * 4);
        for (unsigned i = 0; i < w * h; ++i) {
            pixels[4*i+2] = bytes[i*channels];
            if (channels == 2) pixels[4*i+1] = bytes[i*channels+1];
        }
        return CreatePixelTexture(pixels, w * 4, w, h);
    };
    if (!area_) area_ = lookup(areaTexBytes, AREATEX_WIDTH, AREATEX_HEIGHT, 2);
    if (!search_) search_ = lookup(searchTexBytes, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1);
    if (!area_ || !search_) return false;
    const float metrics[8] = {1.f / t.w, 1.f / t.h, float(t.w), float(t.h)};
    auto run = [&](Aux& dst, DXGI_FORMAT format, const char* entry, ID3D12Resource* first,
                   DXGI_FORMAT input, ID3D12Resource* second = nullptr, ID3D12Resource* third = nullptr) {
        if (!EnsureAux(dst, format, t.w, t.h, true, false) ||
            !EnsurePassPipeline(kSmaa, entry, format, -1)) return false;
        Transition(dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        auto rh = Cpu(rtv_heap_.Get(), dst.rtv, rtv_inc_);
        if (&dst == &edges_) {
            float zero[4] = {};
            cl_->ClearRenderTargetView(rh, zero, 0, nullptr); // Edge detection discards flat pixels.
        }
        ID3D12Resource* inputs[] = {first, second, third};
        DXGI_FORMAT formats[] = {input, kBgra, kBgra};
        Pass(kSmaa, entry, format, rh, t.w, t.h, inputs, formats, metrics, -1);
        Transition(dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        return true;
    };
    Transition(t.res.Get(), t.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (!run(edges_, DXGI_FORMAT_R8G8_UNORM, "edgesPS", t.res.Get(), t.fmt) ||
        !run(weights_, kBgra, "weightsPS", edges_.res.Get(), edges_.fmt, area_.Get(), search_.Get()) ||
        !run(blended_, kBgra, "blendPS", t.res.Get(), t.fmt, weights_.res.Get())) return false;
    LOG_FIRST(1, "AA: SMAA 1x High %ux%u", t.w, t.h);
    return true;
}
