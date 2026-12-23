#include "glb_loader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string_view>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace turismo::render_internal {

namespace {

uint32_t readU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t readU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

int16_t readS16Le(const uint8_t* p) {
    return static_cast<int16_t>(readU16Le(p));
}

float readF32Le(const uint8_t* p) {
    float v = 0.0f;
    std::memcpy(&v, p, sizeof(float));
    return v;
}

// ============================================================================
// Minimal self-contained JSON parser for glTF 2.0 metadata
// ============================================================================
struct JsonVal {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<JsonVal> arrVal;
    std::map<std::string, JsonVal> objVal;

    const JsonVal* get(std::string_view key) const {
        if (type != Type::Object) return nullptr;
        auto it = objVal.find(std::string(key));
        return (it != objVal.end()) ? &it->second : nullptr;
    }

    int asInt(int def = 0) const {
        return (type == Type::Number) ? static_cast<int>(std::llround(numVal)) : def;
    }
    float asFloat(float def = 0.0f) const {
        return (type == Type::Number) ? static_cast<float>(numVal) : def;
    }
    bool asBool(bool def = false) const {
        return (type == Type::Bool) ? boolVal : def;
    }
    std::string_view asStr() const {
        return (type == Type::String) ? std::string_view(strVal) : std::string_view{};
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonVal& out) {
        skipWs();
        if (!parseValue(out)) return false;
        skipWs();
        return true;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;

    void skipWs() {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\n' || src_[pos_] == '\r')) {
            ++pos_;
        }
    }

    bool parseValue(JsonVal& out) {
        skipWs();
        if (pos_ >= src_.size()) return false;
        const char ch = src_[pos_];
        if (ch == '{') return parseObject(out);
        if (ch == '[') return parseArray(out);
        if (ch == '"') {
            out = JsonVal{};
            out.type = JsonVal::Type::String;
            return parseString(out.strVal);
        }
        if (ch == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = JsonVal{};
            out.type = JsonVal::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (ch == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = JsonVal{};
            out.type = JsonVal::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (ch == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = JsonVal{};
            return true;
        }
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
            return parseNumber(out);
        }
        return false;
    }

    bool parseString(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (pos_ + 4 > src_.size()) return false;
                        pos_ += 4;
                        out.push_back('?');
                        break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseNumber(JsonVal& out) {
        const size_t start = pos_;
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+' ||
                c == '.' || c == 'e' || c == 'E') {
                ++pos_;
            } else {
                break;
            }
        }
        std::string tmp(src_.substr(start, pos_ - start));
        char* endPtr = nullptr;
        const double val = std::strtod(tmp.c_str(), &endPtr);
        if (endPtr == tmp.c_str()) return false;
        out = JsonVal{};
        out.type = JsonVal::Type::Number;
        out.numVal = val;
        return true;
    }

    bool parseArray(JsonVal& out) {
        if (pos_ >= src_.size() || src_[pos_] != '[') return false;
        ++pos_;
        out = JsonVal{};
        out.type = JsonVal::Type::Array;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            JsonVal elem;
            if (!parseValue(elem)) return false;
            out.arrVal.push_back(std::move(elem));
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseObject(JsonVal& out) {
        if (pos_ >= src_.size() || src_[pos_] != '{') return false;
        ++pos_;
        out = JsonVal{};
        out.type = JsonVal::Type::Object;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            JsonVal val;
            if (!parseValue(val)) return false;
            out.objVal.emplace(std::move(key), std::move(val));
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }
};

// ============================================================================
// glTF Accessor helpers
// ============================================================================
int typeComponentCount(std::string_view t) {
    if (t == "SCALAR") return 1;
    if (t == "VEC2") return 2;
    if (t == "VEC3") return 3;
    if (t == "VEC4") return 4;
    if (t == "MAT4") return 16;
    return 0;
}

size_t componentByteSize(int compType) {
    switch (compType) {
        case 5120:  // BYTE
        case 5121:  // UNSIGNED_BYTE
            return 1;
        case 5122:  // SHORT
        case 5123:  // UNSIGNED_SHORT
            return 2;
        case 5125:  // UNSIGNED_INT
        case 5126:  // FLOAT
            return 4;
        default:
            return 0;
    }
}

struct AccessorView {
    const uint8_t* base = nullptr;
    size_t count = 0;
    size_t stride = 0;
    int compType = 0;
    int numComps = 0;
    bool normalized = false;

    bool valid() const { return base != nullptr && count > 0 && numComps > 0 && stride > 0; }

    float readFloat(size_t elemIdx, int compIdx) const {
        if (!valid() || elemIdx >= count || compIdx >= numComps) return 0.0f;
        const uint8_t* p = base + elemIdx * stride + static_cast<size_t>(compIdx) * componentByteSize(compType);
        switch (compType) {
            case 5126: return readF32Le(p);
            case 5120: {
                const int8_t v = static_cast<int8_t>(*p);
                return normalized ? std::max(static_cast<float>(v) / 127.0f, -1.0f) : static_cast<float>(v);
            }
            case 5121: {
                const uint8_t v = *p;
                return normalized ? static_cast<float>(v) / 255.0f : static_cast<float>(v);
            }
            case 5122: {
                const int16_t v = readS16Le(p);
                return normalized ? std::max(static_cast<float>(v) / 32767.0f, -1.0f) : static_cast<float>(v);
            }
            case 5123: {
                const uint16_t v = readU16Le(p);
                return normalized ? static_cast<float>(v) / 65535.0f : static_cast<float>(v);
            }
            case 5125: {
                return static_cast<float>(readU32Le(p));
            }
            default:
                return 0.0f;
        }
    }

    uint32_t readUint(size_t elemIdx) const {
        if (!valid() || elemIdx >= count) return 0;
        const uint8_t* p = base + elemIdx * stride;
        switch (compType) {
            case 5121: return *p;
            case 5123: return readU16Le(p);
            case 5125: return readU32Le(p);
            default: return 0;
        }
    }
};

AccessorView resolveAccessor(const JsonVal& root,
                             std::span<const uint8_t> binChunk,
                             int accessorIdx) {
    AccessorView view{};
    const JsonVal* accessors = root.get("accessors");
    const JsonVal* bufferViews = root.get("bufferViews");
    if (!accessors || !bufferViews ||
        accessorIdx < 0 || static_cast<size_t>(accessorIdx) >= accessors->arrVal.size()) {
        return view;
    }
    const JsonVal& acc = accessors->arrVal[static_cast<size_t>(accessorIdx)];
    const JsonVal* bvIdxVal = acc.get("bufferView");
    if (!bvIdxVal) return view;
    const int bvIdx = bvIdxVal->asInt(-1);
    if (bvIdx < 0 || static_cast<size_t>(bvIdx) >= bufferViews->arrVal.size()) return view;
    const JsonVal& bv = bufferViews->arrVal[static_cast<size_t>(bvIdx)];

    const size_t bvOffset = static_cast<size_t>(bv.get("byteOffset") ? bv.get("byteOffset")->asInt(0) : 0);
    const size_t bvLength = static_cast<size_t>(bv.get("byteLength") ? bv.get("byteLength")->asInt(0) : 0);
    const size_t accOffset = static_cast<size_t>(acc.get("byteOffset") ? acc.get("byteOffset")->asInt(0) : 0);

    view.compType = acc.get("componentType") ? acc.get("componentType")->asInt(0) : 0;
    view.numComps = acc.get("type") ? typeComponentCount(acc.get("type")->asStr()) : 0;
    view.count = static_cast<size_t>(acc.get("count") ? acc.get("count")->asInt(0) : 0);
    view.normalized = acc.get("normalized") ? acc.get("normalized")->asBool(false) : false;

    const size_t elemBytes = componentByteSize(view.compType) * static_cast<size_t>(view.numComps);
    if (elemBytes == 0 || view.count == 0) return AccessorView{};

    const size_t bvStride = static_cast<size_t>(bv.get("byteStride") ? bv.get("byteStride")->asInt(0) : 0);
    view.stride = (bvStride > 0) ? bvStride : elemBytes;

    const size_t totalStart = bvOffset + accOffset;
    const size_t totalEnd = totalStart + (view.count - 1) * view.stride + elemBytes;
    if (bvOffset + bvLength > binChunk.size() || totalEnd > binChunk.size()) {
        return AccessorView{};
    }
    view.base = binChunk.data() + totalStart;
    return view;
}

Vec3 transformPointMat4(const Mat4& m, const Vec3& p) {
    return {
        m.m[0] * p.x + m.m[4] * p.y + m.m[8]  * p.z + m.m[12],
        m.m[1] * p.x + m.m[5] * p.y + m.m[9]  * p.z + m.m[13],
        m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14]
    };
}

Vec3 transformDirMat4(const Mat4& m, const Vec3& d) {
    return Vec3{
        m.m[0] * d.x + m.m[4] * d.y + m.m[8]  * d.z,
        m.m[1] * d.x + m.m[5] * d.y + m.m[9]  * d.z,
        m.m[2] * d.x + m.m[6] * d.y + m.m[10] * d.z
    }.normalized();
}

Mat4 makeScaleMat4(const Vec3& s) {
    Mat4 m = Mat4::identity();
    m.m[0] = s.x;
    m.m[5] = s.y;
    m.m[10] = s.z;
    return m;
}

Mat4 readNodeLocalMatrix(const JsonVal& node) {
    if (const JsonVal* mat = node.get("matrix"); mat && mat->arrVal.size() == 16) {
        Mat4 m{};
        for (size_t i = 0; i < 16; ++i) {
            m.m[i] = mat->arrVal[i].asFloat(i % 5 == 0 ? 1.0f : 0.0f);
        }
        return m;
    }
    Vec3 t{};
    Quat r = Quat::identity();
    Vec3 s{1.0f, 1.0f, 1.0f};
    if (const JsonVal* tv = node.get("translation"); tv && tv->arrVal.size() == 3) {
        t = {tv->arrVal[0].asFloat(0.0f), tv->arrVal[1].asFloat(0.0f), tv->arrVal[2].asFloat(0.0f)};
    }
    if (const JsonVal* rv = node.get("rotation"); rv && rv->arrVal.size() == 4) {
        r = Quat{rv->arrVal[0].asFloat(0.0f), rv->arrVal[1].asFloat(0.0f),
                 rv->arrVal[2].asFloat(0.0f), rv->arrVal[3].asFloat(1.0f)}.normalized();
    }
    if (const JsonVal* sv = node.get("scale"); sv && sv->arrVal.size() == 3) {
        s = {sv->arrVal[0].asFloat(1.0f), sv->arrVal[1].asFloat(1.0f), sv->arrVal[2].asFloat(1.0f)};
    }
    return Mat4::fromPose(Pose{r, t}) * makeScaleMat4(s);
}

void computeFallbackTangents(GlbPrimitive& prim) {
    if (prim.vertices.empty() || prim.indices.size() < 3) return;
    std::vector<Vec3> tanAccum(prim.vertices.size(), Vec3{});
    for (size_t i = 0; i + 2 < prim.indices.size(); i += 3) {
        const uint32_t i0 = prim.indices[i + 0];
        const uint32_t i1 = prim.indices[i + 1];
        const uint32_t i2 = prim.indices[i + 2];
        if (i0 >= prim.vertices.size() || i1 >= prim.vertices.size() || i2 >= prim.vertices.size()) continue;
        const Vec3& p0 = prim.vertices[i0].pos;
        const Vec3& p1 = prim.vertices[i1].pos;
        const Vec3& p2 = prim.vertices[i2].pos;
        const Vec2& uv0 = prim.vertices[i0].uv;
        const Vec2& uv1 = prim.vertices[i1].uv;
        const Vec2& uv2 = prim.vertices[i2].uv;

        const Vec3 e1 = p1 - p0;
        const Vec3 e2 = p2 - p0;
        const float du1 = uv1.x - uv0.x;
        const float dv1 = uv1.y - uv0.y;
        const float du2 = uv2.x - uv0.x;
        const float dv2 = uv2.y - uv0.y;
        const float det = du1 * dv2 - du2 * dv1;
        if (std::abs(det) < 1e-8f) continue;
        const float inv = 1.0f / det;
        const Vec3 t = (e1 * dv2 - e2 * dv1) * inv;
        tanAccum[i0] += t;
        tanAccum[i1] += t;
        tanAccum[i2] += t;
    }
    for (size_t i = 0; i < prim.vertices.size(); ++i) {
        const Vec3& n = prim.vertices[i].normal;
        Vec3 t = tanAccum[i];
        t = t - n * n.dot(t);
        if (t.lengthSq() < 1e-8f) {
            Vec3 ref = (std::abs(n.x) < 0.9f) ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
            t = n.cross(ref);
        }
        t = t.normalized();
        prim.vertices[i].tangent = {t.x, t.y, t.z, 1.0f};
    }
}

bool decodeImageFromGlb(const JsonVal& root,
                        std::span<const uint8_t> binChunk,
                        int imageIdx,
                        RgbaTexture& outTex) {
    const JsonVal* images = root.get("images");
    const JsonVal* bufferViews = root.get("bufferViews");
    if (!images || !bufferViews || imageIdx < 0 ||
        static_cast<size_t>(imageIdx) >= images->arrVal.size()) {
        return false;
    }
    const JsonVal& img = images->arrVal[static_cast<size_t>(imageIdx)];
    const JsonVal* bvIdxVal = img.get("bufferView");
    if (!bvIdxVal) return false;
    const int bvIdx = bvIdxVal->asInt(-1);
    if (bvIdx < 0 || static_cast<size_t>(bvIdx) >= bufferViews->arrVal.size()) return false;
    const JsonVal& bv = bufferViews->arrVal[static_cast<size_t>(bvIdx)];
    const size_t offset = static_cast<size_t>(bv.get("byteOffset") ? bv.get("byteOffset")->asInt(0) : 0);
    const size_t length = static_cast<size_t>(bv.get("byteLength") ? bv.get("byteLength")->asInt(0) : 0);
    if (length == 0 || offset + length > binChunk.size()) return false;

    int w = 0, h = 0, comp = 0;
    // Do NOT vertically flip: glTF UV (0,0) is top-left, matching row 0 of glTexImage2D.
    stbi_set_flip_vertically_on_load(0);
    stbi_uc* pixels = stbi_load_from_memory(binChunk.data() + offset,
                                            static_cast<int>(length),
                                            &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return false;
    }
    outTex.width = w;
    outTex.height = h;
    outTex.rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(pixels);
    return true;
}

int resolveTextureImageIdx(const JsonVal& root, int texIdx) {
    const JsonVal* textures = root.get("textures");
    if (!textures || texIdx < 0 || static_cast<size_t>(texIdx) >= textures->arrVal.size()) {
        return -1;
    }
    const JsonVal* src = textures->arrVal[static_cast<size_t>(texIdx)].get("source");
    return src ? src->asInt(-1) : -1;
}

std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::vector<GlbPrimitive>* routeNodeTarget(std::string_view nodeName, GlbCockpitAsset& asset) {
    const std::string lower = toLowerAscii(nodeName);
    if (lower.find("steeringwheel") != std::string::npos ||
        lower.find("steering_wheel") != std::string::npos) {
        return &asset.steeringWheel;
    }
    if (lower.find("mirrorglass") != std::string::npos ||
        lower.find("mirror_glass") != std::string::npos) {
        return &asset.mirrorGlass;
    }
    if (lower.find("mirrorhousing") != std::string::npos ||
        lower.find("mirror_housing") != std::string::npos) {
        return &asset.mirrorHousing;
    }
    if (lower.find("gaugecluster") != std::string::npos ||
        lower.find("gauge_cluster") != std::string::npos) {
        return &asset.gaugeClusterBase;
    }
    if (lower.find("digitallcd") != std::string::npos ||
        lower.find("digital_lcd") != std::string::npos) {
        return &asset.digitalLcd;
    }
    return &asset.cockpitShell;
}

void detectUvOrientation(GlbPrimitive& prim) {
    if (prim.vertices.empty()) return;
    float minY = 1e9f, maxY = -1e9f;
    float vAtMinY = 0.0f, vAtMaxY = 1.0f;
    for (const auto& vert : prim.vertices) {
        if (vert.pos.y < minY) {
            minY = vert.pos.y;
            vAtMinY = vert.uv.y;
        }
        if (vert.pos.y > maxY) {
            maxY = vert.pos.y;
            vAtMaxY = vert.uv.y;
        }
    }
    prim.uvTopIsZero = (vAtMaxY < vAtMinY);
}

void appendMeshPrimitives(const JsonVal& root,
                          std::span<const uint8_t> binChunk,
                          int meshIdx,
                          const Mat4& worldMat,
                          bool bakeWorldTransform,
                          std::vector<GlbPrimitive>& dst) {
    const JsonVal* meshes = root.get("meshes");
    if (!meshes || meshIdx < 0 || static_cast<size_t>(meshIdx) >= meshes->arrVal.size()) return;
    const JsonVal& mesh = meshes->arrVal[static_cast<size_t>(meshIdx)];
    const JsonVal* prims = mesh.get("primitives");
    if (!prims) return;

    for (const JsonVal& primJson : prims->arrVal) {
        const int mode = primJson.get("mode") ? primJson.get("mode")->asInt(4) : 4;
        if (mode != 4) continue;  // Only TRIANGLES
        const JsonVal* attrs = primJson.get("attributes");
        if (!attrs) continue;
        const JsonVal* posAccVal = attrs->get("POSITION");
        if (!posAccVal) continue;
        const AccessorView posView = resolveAccessor(root, binChunk, posAccVal->asInt(-1));
        if (!posView.valid()) continue;

        const AccessorView normView = attrs->get("NORMAL")
            ? resolveAccessor(root, binChunk, attrs->get("NORMAL")->asInt(-1))
            : AccessorView{};
        const AccessorView tanView = attrs->get("TANGENT")
            ? resolveAccessor(root, binChunk, attrs->get("TANGENT")->asInt(-1))
            : AccessorView{};
        const AccessorView uvView = attrs->get("TEXCOORD_0")
            ? resolveAccessor(root, binChunk, attrs->get("TEXCOORD_0")->asInt(-1))
            : AccessorView{};
        const AccessorView colView = attrs->get("COLOR_0")
            ? resolveAccessor(root, binChunk, attrs->get("COLOR_0")->asInt(-1))
            : AccessorView{};

        GlbPrimitive outPrim{};
        outPrim.materialIndex = primJson.get("material") ? primJson.get("material")->asInt(-1) : -1;
        outPrim.vertices.resize(posView.count);

        for (size_t i = 0; i < posView.count; ++i) {
            Vec3 p{posView.readFloat(i, 0), posView.readFloat(i, 1), posView.readFloat(i, 2)};
            Vec3 n = normView.valid()
                         ? Vec3{normView.readFloat(i, 0), normView.readFloat(i, 1), normView.readFloat(i, 2)}.normalized()
                         : Vec3{0.0f, 1.0f, 0.0f};
            Vec4 t = tanView.valid()
                         ? Vec4{tanView.readFloat(i, 0), tanView.readFloat(i, 1), tanView.readFloat(i, 2), tanView.readFloat(i, 3)}
                         : Vec4{1.0f, 0.0f, 0.0f, 1.0f};

            if (bakeWorldTransform) {
                p = transformPointMat4(worldMat, p);
                n = transformDirMat4(worldMat, n);
                const Vec3 td = transformDirMat4(worldMat, {t.x, t.y, t.z});
                t = {td.x, td.y, td.z, t.w};
            }

            const Vec2 uv = uvView.valid()
                                ? Vec2{uvView.readFloat(i, 0), uvView.readFloat(i, 1)}
                                : Vec2{0.0f, 0.0f};

            ColorRgba8 col{255, 255, 255, 255};
            if (colView.valid()) {
                col.r = static_cast<uint8_t>(std::clamp(colView.readFloat(i, 0) * 255.0f, 0.0f, 255.0f));
                col.g = static_cast<uint8_t>(std::clamp(colView.readFloat(i, 1) * 255.0f, 0.0f, 255.0f));
                col.b = static_cast<uint8_t>(std::clamp(colView.readFloat(i, 2) * 255.0f, 0.0f, 255.0f));
                if (colView.numComps >= 4) {
                    col.a = static_cast<uint8_t>(std::clamp(colView.readFloat(i, 3) * 255.0f, 0.0f, 255.0f));
                }
            }

            outPrim.vertices[i] = GlbVertex{p, n, t, uv, col};
            outPrim.bounds.expand(p);
        }

        if (const JsonVal* idxVal = primJson.get("indices")) {
            const AccessorView idxView = resolveAccessor(root, binChunk, idxVal->asInt(-1));
            if (idxView.valid()) {
                outPrim.indices.resize(idxView.count);
                for (size_t i = 0; i < idxView.count; ++i) {
                    outPrim.indices[i] = idxView.readUint(i);
                }
            }
        } else {
            outPrim.indices.resize(outPrim.vertices.size());
            for (size_t i = 0; i < outPrim.vertices.size(); ++i) {
                outPrim.indices[i] = static_cast<uint32_t>(i);
            }
        }

        if (!tanView.valid()) {
            computeFallbackTangents(outPrim);
        }
        detectUvOrientation(outPrim);
        dst.push_back(std::move(outPrim));
    }
}

void traverseNode(const JsonVal& root,
                  std::span<const uint8_t> binChunk,
                  int nodeIdx,
                  const Mat4& parentMat,
                  GlbCockpitAsset& asset,
                  bool& foundWheelNode) {
    const JsonVal* nodes = root.get("nodes");
    if (!nodes || nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodes->arrVal.size()) return;
    const JsonVal& node = nodes->arrVal[static_cast<size_t>(nodeIdx)];
    const Mat4 worldMat = parentMat * readNodeLocalMatrix(node);
    const std::string_view name = node.get("name") ? node.get("name")->asStr() : std::string_view{};

    if (const JsonVal* meshVal = node.get("mesh")) {
        auto* target = routeNodeTarget(name, asset);
        const bool isWheel = (target == &asset.steeringWheel);
        if (isWheel) {
            foundWheelNode = true;
            // Keep SteeringWheel centered at local origin (0,0,0) for dynamic rotation around steeringWheelHubLocal.
            const Vec3 nodeOrigin{worldMat.m[12], worldMat.m[13], worldMat.m[14]};
            if (nodeOrigin.lengthSq() > 1e-4f) {
                asset.steeringWheelHubPos = nodeOrigin;
            }
            // Apply rotation/scale only (strip translation) if any, or leave local if already centered
            Mat4 localOnly = worldMat;
            localOnly.m[12] = 0.0f;
            localOnly.m[13] = 0.0f;
            localOnly.m[14] = 0.0f;
            const Vec3 zCol{localOnly.m[8], localOnly.m[9], localOnly.m[10]};
            if (zCol.lengthSq() > 1e-5f) {
                asset.steeringWheelSpinAxis = zCol.normalized();
                asset.steeringWheelTiltRad = std::atan2(-asset.steeringWheelSpinAxis.y, asset.steeringWheelSpinAxis.z);
            }
            appendMeshPrimitives(root, binChunk, meshVal->asInt(-1), localOnly, true, *target);
        } else {
            appendMeshPrimitives(root, binChunk, meshVal->asInt(-1), worldMat, true, *target);
        }
    }

    if (const JsonVal* children = node.get("children")) {
        for (const JsonVal& c : children->arrVal) {
            traverseNode(root, binChunk, c.asInt(-1), worldMat, asset, foundWheelNode);
        }
    }
}

bool readWholeFileBytes(const std::string& path, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) return false;
    const std::streamsize size = f.tellg();
    if (size <= 0) return false;
    f.seekg(0, std::ios::beg);
    outBytes.resize(static_cast<size_t>(size));
    return static_cast<bool>(f.read(reinterpret_cast<char*>(outBytes.data()), size));
}

bool parseGlbChunksAndJson(std::span<const uint8_t> glbBytes,
                           JsonVal& outRoot,
                           std::span<const uint8_t>& outBinChunk) {
    if (glbBytes.size() < 12) return false;
    const uint32_t magic = readU32Le(glbBytes.data());
    const uint32_t version = readU32Le(glbBytes.data() + 4);
    const uint32_t totalLen = readU32Le(glbBytes.data() + 8);
    if (magic != 0x46546C67u || version != 2u || totalLen > glbBytes.size()) {
        return false;
    }

    std::string_view jsonText;
    outBinChunk = {};
    size_t cursor = 12;
    while (cursor + 8 <= totalLen) {
        const uint32_t chunkLen = readU32Le(glbBytes.data() + cursor);
        const uint32_t chunkType = readU32Le(glbBytes.data() + cursor + 4);
        cursor += 8;
        if (cursor + chunkLen > totalLen) return false;
        if (chunkType == 0x4E4F534Au) {  // "JSON"
            jsonText = std::string_view(reinterpret_cast<const char*>(glbBytes.data() + cursor), chunkLen);
        } else if (chunkType == 0x004E4942u) {  // "BIN\0"
            outBinChunk = glbBytes.subspan(cursor, chunkLen);
        }
        cursor += (chunkLen + 3u) & ~3u;
    }
    if (jsonText.empty() || outBinChunk.empty()) return false;

    JsonParser parser(jsonText);
    return parser.parse(outRoot) && outRoot.type == JsonVal::Type::Object;
}

void parseGlbImagesAndMaterials(const JsonVal& root,
                                std::span<const uint8_t> binChunk,
                                std::vector<RgbaTexture>& outImages,
                                std::vector<GlbMaterial>& outMaterials) {
    if (const JsonVal* images = root.get("images")) {
        outImages.resize(images->arrVal.size());
        for (size_t i = 0; i < images->arrVal.size(); ++i) {
            decodeImageFromGlb(root, binChunk, static_cast<int>(i), outImages[i]);
        }
    }
    if (const JsonVal* mats = root.get("materials")) {
        outMaterials.reserve(mats->arrVal.size());
        for (const JsonVal& mj : mats->arrVal) {
            GlbMaterial mat{};
            if (const JsonVal* nm = mj.get("name")) mat.name = std::string(nm->asStr());
            mat.doubleSided = mj.get("doubleSided") ? mj.get("doubleSided")->asBool(false) : false;

            if (const JsonVal* pbr = mj.get("pbrMetallicRoughness")) {
                if (const JsonVal* bc = pbr->get("baseColorFactor"); bc && bc->arrVal.size() == 4) {
                    mat.baseColorFactor = {
                        bc->arrVal[0].asFloat(1.0f), bc->arrVal[1].asFloat(1.0f),
                        bc->arrVal[2].asFloat(1.0f), bc->arrVal[3].asFloat(1.0f)
                    };
                }
                mat.metallicFactor = pbr->get("metallicFactor") ? pbr->get("metallicFactor")->asFloat(1.0f) : 1.0f;
                mat.roughnessFactor = pbr->get("roughnessFactor") ? pbr->get("roughnessFactor")->asFloat(1.0f) : 1.0f;
                if (const JsonVal* bct = pbr->get("baseColorTexture"); bct && bct->get("index")) {
                    mat.baseColorImage = resolveTextureImageIdx(root, bct->get("index")->asInt(-1));
                }
                if (const JsonVal* mrt = pbr->get("metallicRoughnessTexture"); mrt && mrt->get("index")) {
                    mat.ormImage = resolveTextureImageIdx(root, mrt->get("index")->asInt(-1));
                }
            }
            if (const JsonVal* nt = mj.get("normalTexture")) {
                if (nt->get("index")) {
                    mat.normalImage = resolveTextureImageIdx(root, nt->get("index")->asInt(-1));
                }
                if (nt->get("scale")) mat.normalScale = nt->get("scale")->asFloat(1.0f);
            }
            if (const JsonVal* ot = mj.get("occlusionTexture"); ot && ot->get("index")) {
                mat.occlusionImage = resolveTextureImageIdx(root, ot->get("index")->asInt(-1));
                if (mat.ormImage < 0) mat.ormImage = mat.occlusionImage;
            }
            if (const JsonVal* et = mj.get("emissiveTexture"); et && et->get("index")) {
                mat.emissiveImage = resolveTextureImageIdx(root, et->get("index")->asInt(-1));
            }
            if (const JsonVal* ef = mj.get("emissiveFactor"); ef && ef->arrVal.size() == 3) {
                mat.emissiveFactor = {ef->arrVal[0].asFloat(0.0f), ef->arrVal[1].asFloat(0.0f), ef->arrVal[2].asFloat(0.0f)};
            }
            outMaterials.push_back(std::move(mat));
        }
    }
}

void traverseCustomPartsNode(const JsonVal& root,
                             std::span<const uint8_t> binChunk,
                             int nodeIdx,
                             const Mat4& parentMat,
                             CustomPartsAsset& asset) {
    const JsonVal* nodes = root.get("nodes");
    if (!nodes || nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= nodes->arrVal.size()) return;
    const JsonVal& node = nodes->arrVal[static_cast<size_t>(nodeIdx)];
    const Mat4 worldMat = parentMat * readNodeLocalMatrix(node);
    const std::string_view name = node.get("name") ? node.get("name")->asStr() : std::string_view{};
    const std::string lower = toLowerAscii(name);

    if (const JsonVal* meshVal = node.get("mesh"); meshVal && !lower.empty()) {
        CustomPartMesh part{};
        part.name = lower;
        const bool isOriginPivotPart =
            (lower.rfind("wheel_", 0) == 0) ||
            (lower.rfind("rim_", 0) == 0) ||
            (lower.rfind("charm_", 0) == 0);
        if (isOriginPivotPart) {
            // Preserve local orientation/scale centered around (0,0,0) for runtime wheel/rim/charm mounting.
            Mat4 localOnly = worldMat;
            localOnly.m[12] = 0.0f;
            localOnly.m[13] = 0.0f;
            localOnly.m[14] = 0.0f;
            const Vec3 zCol{localOnly.m[8], localOnly.m[9], localOnly.m[10]};
            if (zCol.lengthSq() > 1e-5f) {
                part.spinAxis = zCol.normalized();
            }
            appendMeshPrimitives(root, binChunk, meshVal->asInt(-1), localOnly, true, part.primitives);
        } else {
            appendMeshPrimitives(root, binChunk, meshVal->asInt(-1), worldMat, true, part.primitives);
        }
        for (const auto& prim : part.primitives) {
            asset.totalTriangles += prim.indices.size() / 3;
            for (const auto& v : prim.vertices) part.bounds.expand(v.pos);
        }
        if (lower.rfind("rim_", 0) == 0 && !part.primitives.empty() && part.bounds.valid()) {
            const Vec3 sz = part.bounds.size();
            // If axle is X (smallest extent along X), determine which side has outer spoke faces
            if (sz.x <= sz.y && sz.x <= sz.z) {
                part.outerFaceIsPosX = (std::abs(part.bounds.max.x) >= std::abs(part.bounds.min.x));
            }
        }
        if (!part.primitives.empty()) {
            asset.parts.emplace(lower, std::move(part));
        }
    }

    if (const JsonVal* children = node.get("children")) {
        for (const JsonVal& c : children->arrVal) {
            traverseCustomPartsNode(root, binChunk, c.asInt(-1), worldMat, asset);
        }
    }
}

}  // namespace

const CustomPartMesh* CustomPartsAsset::findPart(std::string_view name) const {
    const auto it = parts.find(toLowerAscii(name));
    return (it != parts.end()) ? &it->second : nullptr;
}

bool parseCockpitGlb(std::span<const uint8_t> glbBytes, GlbCockpitAsset& outAsset) {
    outAsset = GlbCockpitAsset{};
    JsonVal root;
    std::span<const uint8_t> binChunk;
    if (!parseGlbChunksAndJson(glbBytes, root, binChunk)) {
        return false;
    }

    parseGlbImagesAndMaterials(root, binChunk, outAsset.images, outAsset.materials);

    // Traverse scene graph
    bool foundWheelNode = false;
    const Mat4 ident = Mat4::identity();
    int sceneIdx = root.get("scene") ? root.get("scene")->asInt(0) : 0;
    const JsonVal* scenes = root.get("scenes");
    if (scenes && sceneIdx >= 0 && static_cast<size_t>(sceneIdx) < scenes->arrVal.size()) {
        if (const JsonVal* rootNodes = scenes->arrVal[static_cast<size_t>(sceneIdx)].get("nodes")) {
            for (const JsonVal& rn : rootNodes->arrVal) {
                traverseNode(root, binChunk, rn.asInt(-1), ident, outAsset, foundWheelNode);
            }
        }
    } else if (const JsonVal* nodes = root.get("nodes")) {
        for (size_t i = 0; i < nodes->arrVal.size(); ++i) {
            traverseNode(root, binChunk, static_cast<int>(i), ident, outAsset, foundWheelNode);
        }
    }

    // If SteeringWheel vertices weren't centered at (0,0,0), center them and record their hub center
    if (!outAsset.steeringWheel.empty()) {
        Aabb wheelBox;
        for (const auto& p : outAsset.steeringWheel) {
            for (const auto& v : p.vertices) wheelBox.expand(v.pos);
        }
        if (wheelBox.valid() && wheelBox.center().length() > 0.08f) {
            const Vec3 c = wheelBox.center();
            outAsset.steeringWheelHubPos = c;
            for (auto& p : outAsset.steeringWheel) {
                p.bounds = Aabb{};
                for (auto& v : p.vertices) {
                    v.pos -= c;
                    p.bounds.expand(v.pos);
                }
            }
        }
    }

    auto accumulatePart = [&](const std::vector<GlbPrimitive>& prims, Aabb& outBounds) {
        for (const auto& p : prims) {
            outAsset.totalTriangles += p.indices.size() / 3;
            for (const auto& v : p.vertices) outBounds.expand(v.pos);
        }
    };
    Aabb shellBounds, wheelBounds, housingBounds;
    accumulatePart(outAsset.cockpitShell, shellBounds);
    accumulatePart(outAsset.steeringWheel, wheelBounds);
    accumulatePart(outAsset.mirrorHousing, housingBounds);
    accumulatePart(outAsset.mirrorGlass, outAsset.mirrorGlassBounds);
    accumulatePart(outAsset.gaugeClusterBase, outAsset.gaugeClusterBounds);
    accumulatePart(outAsset.digitalLcd, outAsset.digitalLcdBounds);

    outAsset.valid = !outAsset.cockpitShell.empty() && outAsset.totalTriangles > 0;
    return outAsset.valid;
}

bool parseCockpitGlbFile(const std::string& path, GlbCockpitAsset& outAsset) {
    std::vector<uint8_t> bytes;
    if (!readWholeFileBytes(path, bytes)) {
        return false;
    }
    return parseCockpitGlb(bytes, outAsset);
}

bool parseCustomPartsGlb(std::span<const uint8_t> glbBytes, CustomPartsAsset& outAsset) {
    outAsset = CustomPartsAsset{};
    JsonVal root;
    std::span<const uint8_t> binChunk;
    if (!parseGlbChunksAndJson(glbBytes, root, binChunk)) {
        return false;
    }

    parseGlbImagesAndMaterials(root, binChunk, outAsset.images, outAsset.materials);

    const Mat4 ident = Mat4::identity();
    const int sceneIdx = root.get("scene") ? root.get("scene")->asInt(0) : 0;
    const JsonVal* scenes = root.get("scenes");
    if (scenes && sceneIdx >= 0 && static_cast<size_t>(sceneIdx) < scenes->arrVal.size()) {
        if (const JsonVal* rootNodes = scenes->arrVal[static_cast<size_t>(sceneIdx)].get("nodes")) {
            for (const JsonVal& rn : rootNodes->arrVal) {
                traverseCustomPartsNode(root, binChunk, rn.asInt(-1), ident, outAsset);
            }
        }
    } else if (const JsonVal* nodes = root.get("nodes")) {
        for (size_t i = 0; i < nodes->arrVal.size(); ++i) {
            traverseCustomPartsNode(root, binChunk, static_cast<int>(i), ident, outAsset);
        }
    }

    outAsset.valid = !outAsset.parts.empty() && outAsset.totalTriangles > 0;
    return outAsset.valid;
}

bool parseCustomPartsGlbFile(const std::string& path, CustomPartsAsset& outAsset) {
    std::vector<uint8_t> bytes;
    if (!readWholeFileBytes(path, bytes)) {
        return false;
    }
    return parseCustomPartsGlb(bytes, outAsset);
}

bool loadImageFileRgba(const std::string& path, RgbaTexture& outTex) {
    outTex = RgbaTexture{};
    std::vector<uint8_t> bytes;
    if (!readWholeFileBytes(path, bytes)) {
        return false;
    }
    int w = 0, h = 0, comp = 0;
    // Flip vertically so OpenGL UV v=0 is bottom and v=1 is top, matching procedural decals.
    stbi_set_flip_vertically_on_load(1);
    stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    stbi_set_flip_vertically_on_load(0);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return false;
    }
    outTex.width = w;
    outTex.height = h;
    outTex.rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(pixels);
    return true;
}

}  // namespace turismo::render_internal
