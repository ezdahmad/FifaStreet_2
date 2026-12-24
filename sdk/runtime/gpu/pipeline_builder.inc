// Shaders and pipelines made before the draws that need them. Making one inside a frame stops the game: the first
// gamebreaker of a run needed five shaders and seven pipelines at once, a fifth of a second. The pipelines a run used
// are remembered as recipes, and the next run makes them on threads of its own as soon as the title has loaded the
// vertex programs and combiners they are for. The release carries a list of recipes, so a first run is ready too. A
// recipe names the title's shaders by hash and holds none of their code. Compiled shaders are kept beside the
// recipes, on the player's own disk only.

// everything of a vertex shader but its program
struct VertexRecipe {
    uint64_t program;  // Hash of its instructions | 1, 0 for the fixed function pipeline
    uint64_t decode;
    uint32_t regs;
    uint32_t quad;
    uint32_t motion;
    uint32_t pretransformed;
    FixedKey fixed;
};
// everything of a pixel shader but its combiners
struct PixelRecipe {
    uint64_t combiners;  // Hash of them | 1, 0 for the fixed function stages
    PixelKey key;        // with them zeroed
};
// a pipeline apart from the resolution and anti-aliasing it was made for
struct PipelineRecipe {
    uint64_t vs, ps;            // Hash of the recipes
    PsoKey key;                 // without shaders and sample count, the slope per console pixel
    uint32_t frame;             // draws to a surface of the screen's size, which is the multisampled kind
    uint32_t depth_w, depth_h;  // the depth buffer's console size
};
// Raised when a field changes meaning, sizes are checked by themselves. Both files start again then.
constexpr uint32_t kRecipeVersion = 1;
enum RecordType : uint32_t { kVertexRecord = 1, kPixelRecord, kPipelineRecord, kBytecodeRecord };
constexpr uint64_t kPipelineFileLimit = 64ull << 20;

template <typename T>
uint64_t RecipeId(const T& r) { return Hash(&r, sizeof(r)); }

uint64_t ProgramHash(const std::vector<uint32_t>& program) { return Hash(program.data(), program.size() * 4) | 1; }

std::string VertexHlsl(const VertexRecipe& r, const std::vector<uint32_t>& program) {
    std::string src = r.program ? VertexProgramHlsl(program, uint16_t(r.regs), r.decode, r.motion != 0)
                                : FixedVertexHlsl(uint16_t(r.regs), r.pretransformed != 0, r.decode, r.fixed);
    return r.quad ? QuadHlsl(std::move(src)) : src;
}

// the key's vertex attributes, ATTR0 to ATTR15 in register order; returns how many
uint32_t FillInputLayout(const PsoKey& k, D3D12_INPUT_ELEMENT_DESC el[16]) {
    uint32_t n = 0;
    for (uint32_t r = 0; r < 16; r++) {
        if (!((k.regs >> r) & 1)) continue;
        uint32_t e = k.elements[r];
        el[n++] = {"ATTR", r, DXGI_FORMAT(e & 0xFF), (e >> 8) & 0xFF, e >> 16,
                   D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    }
    return n;
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyType(uint32_t topo) {
    switch (topo) {
        case 0: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case 1: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        default: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

constexpr uint32_t kFillWireframe = 0x1B01;  // D3DFILL_WIREFRAME
constexpr uint32_t kCullCw = 0x900;          // D3DCULL_CW

void FillDepthStencilDesc(const PsoKey& k, D3D12_DEPTH_STENCIL_DESC& ds) {
    ds.DepthEnable = k.zen;
    ds.DepthWriteMask = k.zwrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = Cmp(k.zfunc);
    ds.StencilEnable = k.sten;
    ds.StencilReadMask = UINT8(k.smask);
    ds.StencilWriteMask = UINT8(k.swmask);
    D3D12_DEPTH_STENCILOP_DESC so{StencilOp(k.sfail), StencilOp(k.szfail), StencilOp(k.spass), Cmp(k.sfunc)};
    ds.FrontFace = ds.BackFace = so;
}

// everything of the pipeline but its input layout and root signature
void FillPipelineDesc(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps, D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    auto& b = d.BlendState.RenderTarget[0];
    b.BlendEnable = k.blend;
    b.SrcBlend = Blend(k.src, false);
    b.DestBlend = Blend(k.dst, false);
    b.BlendOp = BlendOp(k.op);
    b.SrcBlendAlpha = Blend(k.src, true);
    b.DestBlendAlpha = Blend(k.dst, true);
    b.BlendOpAlpha = BlendOp(k.op);
    b.RenderTargetWriteMask = UINT8(k.wmask);
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = k.fill == kFillWireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = k.cull ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = k.ccw;
    d.RasterizerState.DepthBias = k.zbias;
    d.RasterizerState.SlopeScaledDepthBias = k.zslope;
    d.RasterizerState.DepthClipEnable = TRUE;
    FillDepthStencilDesc(k, d.DepthStencilState);
    d.PrimitiveTopologyType = TopologyType(k.topo);
    d.NumRenderTargets = k.has_rt ? 1 : 0;
    d.RTVFormats[0] = k.has_rt ? DXGI_FORMAT(k.rtfmt) : DXGI_FORMAT_UNKNOWN;
    if (k.mv && k.has_rt) {
        // motion only where the colour is opaque, the reactive mask kept at its largest
        d.NumRenderTargets = 3;
        d.RTVFormats[1] = DXGI_FORMAT_R16G16_FLOAT;
        d.RTVFormats[2] = DXGI_FORMAT_R8_UNORM;
        d.BlendState.IndependentBlendEnable = TRUE;
        auto& m = d.BlendState.RenderTarget[1];
        m.BlendEnable = FALSE;
        m.RenderTargetWriteMask = k.blend ? 0 : UINT8(D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN);
        auto& r = d.BlendState.RenderTarget[2];
        r.BlendEnable = TRUE;
        r.SrcBlend = r.SrcBlendAlpha = D3D12_BLEND_ONE;
        r.DestBlend = r.DestBlendAlpha = D3D12_BLEND_ONE;
        r.BlendOp = r.BlendOpAlpha = D3D12_BLEND_OP_MAX;
        r.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;
    }
    d.DSVFormat = k.has_ds ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = k.samples;
    d.RasterizerState.MultisampleEnable = k.samples > 1;
}

// a point is drawn as its whole console pixel by a geometry shader, solid, front facing and never culled
void ExpandPoints(D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, ID3DBlob* gs) {
    d.GS = {gs->GetBufferPointer(), gs->GetBufferSize()};
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = FALSE;
}

// Its functions may be called from any thread.
class PipelineBuilder {
public:
    // what a recipe is completed with
    struct Setup {
        float scale = 1;
        bool wide = false;    // surfaces of the screen's size are widened to 16:9
        bool motion = false;  // draws write motion vectors
        uint32_t samples = 1;
        uint32_t guest_w = 0, guest_h = 0;
        bool operator==(const Setup&) const = default;
    };

    void Start(ID3D12Device* dev, ID3D12RootSignature* root) {
        dev_ = dev;
        root_ = root;
        const uint64_t layout = Layout();
        auto load = [&](uint32_t type, const uint8_t* p, uint32_t n) { Load(type, p, n); };
        RecordFile::Read(app::ExeDir() / "resources" / "pipelines.bin", layout, load);
        const size_t shipped = recipes_.size();
        file_.Open(app::CacheDir() / "pipelines.cache", layout, kPipelineFileLimit, load);
        LOGR("pipelines: %zu known, %zu of them from the release, %zu compiled shaders%s", recipes_.size(), shipped,
             blobs_.size(), file_.writable() ? "" : ", not saving");
        // a quarter of the machine at most: the title is loading meanwhile
        const unsigned n = std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u);
        for (unsigned i = 0; i < n; i++) threads_.emplace_back([this] { Run(); });
    }

    // makes every pipeline known for these settings, again whenever they change
    void Prepare(const Setup& s) {
        std::lock_guard lock(m_);
        if (threads_.empty() || (prepared_ && s == setup_)) return;
        setup_ = s;
        prepared_ = true;
        jobs_.clear();
        parked_.clear();
        for (size_t i = 0; i < recipes_.size(); i++) jobs_.push_back(i);
        cv_.notify_all();
    }

    void AddProgram(uint64_t hash, const std::vector<uint32_t>& program) {
        std::lock_guard lock(m_);
        if (programs_.try_emplace(hash, program).second) Unpark();
    }
    void AddCombiners(const Combiners& c) {
        std::lock_guard lock(m_);
        if (combiners_.try_emplace(CombinersHash(c), c).second) Unpark();
    }

    // Shader source to bytecode any thread may keep, null when it does not compile. `built` when it was compiled or
    // waited for just now.
    ComPtr<ID3DBlob> Blob(const std::string& src, const char* entry, const char* profile, uint64_t& hash, bool* built = nullptr) {
        // one source can hold several entry points
        hash = Hash(src.data(), src.size(), Hash(entry, std::strlen(entry), Hash(profile, std::strlen(profile))));
        return Once(blobs_, hash, built, [&] {
            ComPtr<ID3DBlob> code, err;
            HRESULT hr = D3DCompile(src.data(), src.size(), nullptr, nullptr, nullptr, entry, profile,
                                    D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
            if (FAILED(hr)) {
                LOGE("d3d12: %s compile failed: %s", profile, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                LOGE("%s", src.c_str());
                return ComPtr<ID3DBlob>();
            }
            std::vector<uint8_t> b(8 + code->GetBufferSize());
            std::memcpy(b.data(), &hash, 8);
            std::memcpy(b.data() + 8, code->GetBufferPointer(), code->GetBufferSize());
            Save(kBytecodeRecord, b.data(), b.size());
            return ShaderCode::Copy(code->GetBufferPointer(), code->GetBufferSize());
        });
    }

    ComPtr<ID3D12PipelineState> Pipeline(const PsoKey& k, ID3DBlob* vs, ID3DBlob* ps, bool* built = nullptr) {
        return Once(pipelines_, Hash(&k, sizeof(k)), built, [&] {
            D3D12_INPUT_ELEMENT_DESC el[16];
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
            d.InputLayout = {el, FillInputLayout(k, el)};
            d.pRootSignature = root_.Get();
            FillPipelineDesc(k, vs, ps, d);
            ComPtr<ID3DBlob> gs;
            if (k.topo == uint32_t(Topology::Points)) {
                uint64_t hash;
                gs = Blob(PointHlsl(), "main", "gs_5_0", hash);
                if (gs) ExpandPoints(d, gs.Get());
            }
            ComPtr<ID3D12PipelineState> pso;
            if (HRESULT hr = dev_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)); FAILED(hr))
                LOGE("d3d12: pipeline creation failed: %08lX", (unsigned long)hr);
            return pso;
        });
    }

    // a draw needed this pipeline: the next run makes it ahead
    void Learn(const VertexRecipe& v, const PixelRecipe& p, PipelineRecipe r) {
        r.vs = RecipeId(v);
        r.ps = RecipeId(p);
        std::lock_guard lock(m_);
        if (!known_.insert(RecipeId(r)).second) return;
        recipes_.push_back(r);
        if (vertex_.try_emplace(r.vs, v).second) SaveLocked(kVertexRecord, &v, sizeof(v));
        if (pixel_.try_emplace(r.ps, p).second) SaveLocked(kPixelRecord, &p, sizeof(p));
        SaveLocked(kPipelineRecord, &r, sizeof(r));
    }

    static uint64_t CombinersHash(const Combiners& c) { return Hash(&c, sizeof(c)) | 1; }

    ~PipelineBuilder() {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
        WriteSaves();
    }

private:
    template <typename T>
    struct Slot {
        bool done = false;
        ComPtr<T> value;
    };
    struct Record {
        uint32_t type;
        std::vector<uint8_t> bytes;
    };

    static uint64_t Layout() {
        return uint64_t(kRecipeVersion) | uint64_t(sizeof(VertexRecipe)) << 16 | uint64_t(sizeof(PixelRecipe)) << 32 |
               uint64_t(sizeof(PipelineRecipe)) << 48;
    }

    // Whoever needs a thing first makes it, anyone else needing it meanwhile waits for that one.
    template <typename T, typename F>
    ComPtr<T> Once(std::unordered_map<uint64_t, Slot<T>>& m, uint64_t key, bool* built, F&& make) {
        std::unique_lock lock(m_);
        auto [it, fresh] = m.try_emplace(key);
        Slot<T>& s = it->second;  // stays put as the map grows
        if (built) *built = !s.done;
        if (!fresh) {
            made_.wait(lock, [&] { return s.done; });
            return s.value;
        }
        lock.unlock();
        ComPtr<T> v = make();
        lock.lock();
        s.value = v;
        s.done = true;
        made_.notify_all();
        return v;
    }

    void Load(uint32_t type, const uint8_t* p, uint32_t n) {
        auto as = [&](auto& r) {
            if (n != sizeof(r)) return false;
            std::memcpy(&r, p, n);
            return true;
        };
        VertexRecipe v;
        PixelRecipe x;
        PipelineRecipe r;
        if (type == kVertexRecord && as(v)) vertex_.try_emplace(RecipeId(v), v);
        if (type == kPixelRecord && as(x)) pixel_.try_emplace(RecipeId(x), x);
        if (type == kPipelineRecord && as(r) && vertex_.count(r.vs) && pixel_.count(r.ps) && known_.insert(RecipeId(r)).second)
            recipes_.push_back(r);
        if (type == kBytecodeRecord && n > 8) {
            uint64_t hash;
            std::memcpy(&hash, p, 8);
            Slot<ID3DBlob> s;
            s.value = ShaderCode::Copy(p + 8, n - 8);
            s.done = true;
            blobs_.insert_or_assign(hash, std::move(s));
        }
    }

    // recipes waiting for a shader of the title's are looked at again
    void Unpark() {
        if (parked_.empty()) return;
        jobs_.insert(jobs_.end(), parked_.begin(), parked_.end());
        parked_.clear();
        cv_.notify_all();
    }

    void Run() {
        std::unique_lock lock(m_);
        for (;;) {
            cv_.wait(lock, [&] { return stop_ || !jobs_.empty() || !saves_.empty(); });
            if (stop_) return;
            if (jobs_.empty()) {
                lock.unlock();
                WriteSaves();
                lock.lock();
                continue;
            }
            const size_t i = jobs_.front();
            jobs_.pop_front();
            const PipelineRecipe r = recipes_[i];
            const VertexRecipe v = vertex_.at(r.vs);
            PixelRecipe p = pixel_.at(r.ps);
            const Setup s = setup_;
            if (r.key.mv && !s.motion) continue;
            auto program = programs_.find(v.program);
            auto combiners = combiners_.find(p.combiners);
            if ((v.program && program == programs_.end()) || (p.combiners && combiners == combiners_.end())) {
                parked_.push_back(i);
                continue;
            }
            const std::vector<uint32_t> code = v.program ? program->second : std::vector<uint32_t>();
            if (p.combiners) SetCombiners(p.key, combiners->second);
            busy_++;
            lock.unlock();
            const bool made = Make(r, v, code, p.key, s);
            lock.lock();
            made_count_ += made;
            if (!--busy_ && jobs_.empty() && made_count_) {
                LOGR("pipelines: %u made ahead, %zu wait for the game's shaders", made_count_, parked_.size());
                made_count_ = 0;
            }
        }
    }

    // the pipeline a draw with these settings will ask for; true when it was not there yet
    bool Make(const PipelineRecipe& r, const VertexRecipe& v, const std::vector<uint32_t>& program, const PixelKey& p,
              const Setup& s) {
        PsoKey k = r.key;
        auto vs = Blob(VertexHlsl(v, program), "main", "vs_5_0", k.vs);
        auto ps = Blob(PixelHlsl(p), "main", "ps_5_0", k.ps);
        if (!vs || !ps) return false;
        k.samples = r.frame ? s.samples : 1;
        if (k.zslope != 0 && r.depth_w) {
            const bool wide = s.wide && r.depth_w == s.guest_w && r.depth_h == s.guest_h;
            k.zslope *= float(RasterDimensions(r.depth_w, r.depth_h, s.scale, wide).w) / r.depth_w;
        }
        bool built = false;
        Pipeline(k, vs.Get(), ps.Get(), &built);
        return built;
    }

    void Save(uint32_t type, const void* p, size_t n) {
        std::lock_guard lock(m_);
        SaveLocked(type, p, n);
    }
    void SaveLocked(uint32_t type, const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        saves_.push_back({type, {b, b + n}});
        cv_.notify_one();
    }
    void WriteSaves() {
        std::lock_guard file(file_m_);  // first, so records keep their order: a pipeline comes after its shaders
        std::vector<Record> saves;
        {
            std::lock_guard lock(m_);
            saves.swap(saves_);
        }
        for (const Record& r : saves) file_.Add(r.type, r.bytes.data(), uint32_t(r.bytes.size()));
    }

    ComPtr<ID3D12Device> dev_;
    ComPtr<ID3D12RootSignature> root_;
    std::mutex m_, file_m_;
    std::condition_variable cv_, made_;
    std::unordered_map<uint64_t, Slot<ID3DBlob>> blobs_;
    std::unordered_map<uint64_t, Slot<ID3D12PipelineState>> pipelines_;
    std::unordered_map<uint64_t, VertexRecipe> vertex_;
    std::unordered_map<uint64_t, PixelRecipe> pixel_;
    std::vector<PipelineRecipe> recipes_;
    std::unordered_set<uint64_t> known_;  // the ids of recipes_
    std::unordered_map<uint64_t, std::vector<uint32_t>> programs_;  // the title's, by hash
    std::unordered_map<uint64_t, Combiners> combiners_;
    std::deque<size_t> jobs_;     // into recipes_
    std::vector<size_t> parked_;  // for a shader the title has not made yet
    std::vector<Record> saves_;
    RecordFile file_;
    Setup setup_;
    bool prepared_ = false, stop_ = false;
    unsigned busy_ = 0, made_count_ = 0;
    std::vector<std::thread> threads_;
};
