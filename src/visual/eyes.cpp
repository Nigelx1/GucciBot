#include "visual/eyes.hpp"

#include "absense/compat/bot.hpp"
#include "absense/trajectory/trajectory.hpp"
#include "core/GucciBot.hpp"
#include "visual/hit.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace geode::prelude;

namespace gucci::visual::eyes {
    namespace {

        // ---------------------------------------------------------------- what has to be seen

        Kind kindOf(GameObjectType type) {
            switch (type) {
            case GameObjectType::Hazard:
            case GameObjectType::AnimatedHazard:
                return Kind::Hazard;
            case GameObjectType::Solid:
            case GameObjectType::Slope:
            case GameObjectType::Breakable:
                return Kind::Block;
            case GameObjectType::YellowJumpRing:
            case GameObjectType::PinkJumpRing:
            case GameObjectType::GravityRing:
            case GameObjectType::GreenRing:
            case GameObjectType::DropRing:
            case GameObjectType::RedJumpRing:
            case GameObjectType::CustomRing:
            case GameObjectType::DashRing:
            case GameObjectType::GravityDashRing:
            case GameObjectType::SpiderOrb:
            case GameObjectType::TeleportOrb:
                return Kind::Orb;
            case GameObjectType::YellowJumpPad:
            case GameObjectType::PinkJumpPad:
            case GameObjectType::GravityPad:
            case GameObjectType::RedJumpPad:
            case GameObjectType::SpiderPad:
                return Kind::Pad;
            case GameObjectType::InverseGravityPortal:
            case GameObjectType::NormalGravityPortal:
            case GameObjectType::GravityTogglePortal:
            case GameObjectType::ShipPortal:
            case GameObjectType::CubePortal:
            case GameObjectType::BallPortal:
            case GameObjectType::UfoPortal:
            case GameObjectType::WavePortal:
            case GameObjectType::RobotPortal:
            case GameObjectType::SpiderPortal:
            case GameObjectType::SwingPortal:
            case GameObjectType::RegularSizePortal:
            case GameObjectType::MiniSizePortal:
            case GameObjectType::DualPortal:
            case GameObjectType::SoloPortal:
            case GameObjectType::TeleportPortal:
                return Kind::Portal;
            default:
                return Kind::None;
            }
        }

        // ---------------------------------------------------------------- the shapes to draw

        struct Vertex {
            float x, y, u, v;
            GLubyte c[4];
        };
        struct Batch {
            GLuint tex;
            GLint first;
            GLsizei count;
        };

        // The things' shapes for one frame. Kept between frames for its memory.
        struct Shapes {
            std::vector<Vertex> verts;
            std::vector<Batch> batches;

            void clear() {
                verts.clear();
                batches.clear();
            }
            Vertex* add(GLuint tex, size_t count) {
                if (batches.empty() || batches.back().tex != tex)
                    batches.push_back({tex, static_cast<GLint>(verts.size()), 0});
                batches.back().count += static_cast<GLsizei>(count);
                verts.resize(verts.size() + count);
                return verts.data() + verts.size() - count;
            }
        };

        std::array<GLubyte, 4> colorOf(uint16_t id, Kind kind) {
            return {static_cast<GLubyte>(id & 0xFF), static_cast<GLubyte>(id >> 8), static_cast<GLubyte>(kind), 255};
        }

        void put(Vertex& v, CCPoint const& p, float u, float w, std::array<GLubyte, 4> const& c) {
            v = {p.x, p.y, u, w, {c[0], c[1], c[2], c[3]}};
        }

        // Where the texture is asked for nothing: the shader takes the whole
        // shape (blocks, whose picture is often decoration somewhere else).
        constexpr float kFilled = -4.f;

        void addPolygon(Shapes& out, CCAffineTransform const& to, CCPoint const* pts, int count,
                        std::array<GLubyte, 4> const& c) {
            for (int i = 1; i + 1 < count; ++i) {
                auto* v = out.add(0, 3);
                put(v[0], CCPointApplyAffineTransform(pts[0], to), kFilled, kFilled, c);
                put(v[1], CCPointApplyAffineTransform(pts[i], to), kFilled, kFilled, c);
                put(v[2], CCPointApplyAffineTransform(pts[i + 1], to), kFilled, kFilled, c);
            }
        }

        // One sprite's own picture (not its children's). `to` takes a point in
        // the sprite's own space to the level's view.
        void addSprite(Shapes& out, CCSprite* sprite, CCAffineTransform const& to, std::array<GLubyte, 4> const& c) {
            auto* texture = sprite->getTexture();
            CCSize const size = sprite->getTextureRect().size;
            if (!texture || size.width <= 0.f || size.height <= 0.f)
                return;
            CCPoint const at = sprite->getOffsetPosition();
            auto const quad = sprite->getQuad();
            CCPoint const bl = CCPointApplyAffineTransform(at, to);
            CCPoint const br = CCPointApplyAffineTransform(ccp(at.x + size.width, at.y), to);
            CCPoint const tl = CCPointApplyAffineTransform(ccp(at.x, at.y + size.height), to);
            CCPoint const tr = CCPointApplyAffineTransform(ccp(at.x + size.width, at.y + size.height), to);
            auto* v = out.add(texture->getName(), 6);
            put(v[0], bl, quad.bl.texCoords.u, quad.bl.texCoords.v, c);
            put(v[1], br, quad.br.texCoords.u, quad.br.texCoords.v, c);
            put(v[2], tl, quad.tl.texCoords.u, quad.tl.texCoords.v, c);
            v[3] = v[2];
            v[4] = v[1];
            put(v[5], tr, quad.tr.texCoords.u, quad.tr.texCoords.v, c);
        }

        // A sprite and everything under it. `skip`: its glow, which reaches
        // past what kills.
        void addTree(Shapes& out, CCNode* node, CCAffineTransform const& to, std::array<GLubyte, 4> const& c,
                     bool shownOnly, CCNode* skipA, CCNode* skipB, int depth = 0) {
            if (!node || node == skipA || node == skipB || depth > 8)
                return;
            if (shownOnly && !node->isVisible())
                return;
            if (auto* sprite = typeinfo_cast<CCSprite*>(node)) {
                if (!shownOnly || sprite->getOpacity() > 40)
                    addSprite(out, sprite, to, c);
            }
            for (auto* child : CCArrayExt<CCNode*>(node->getChildren()))
                addTree(out, child, CCAffineTransformConcat(child->nodeToParentTransform(), to), c, shownOnly, skipA,
                        skipB, depth + 1);
        }

        // From `node`'s own space to `top`'s.
        CCAffineTransform toAncestor(CCNode* node, CCNode* top) {
            CCAffineTransform t = CCAffineTransformMakeIdentity();
            for (; node && node != top; node = node->getParent())
                t = CCAffineTransformConcat(t, node->nodeToParentTransform());
            return t;
        }

        // GD's box for an object, its flags put back after (as GD's own debug
        // drawing does; see hacks/hitboxes.cpp).
        CCRect boxOf(GameObject* object) {
            bool const rectDirty = object->m_isObjectRectDirty;
            bool const offsetDone = object->m_boxOffsetCalculated;
            CCRect const rect = object->getObjectRect();
            object->m_isObjectRectDirty = rectDirty;
            object->m_boxOffsetCalculated = offsetDone;
            return rect;
        }

        void addObject(Shapes& out, GameObject* object, Kind kind, CCRect const& box, CCAffineTransform const& level,
                       std::array<GLubyte, 4> const& c) {
            if (kind == Kind::Block) {
                CCPoint const lo = box.origin, hi(box.getMaxX(), box.getMaxY());
                if (object->m_objectType == GameObjectType::Slope) {
                    std::array<CCPoint, 3> tri = {lo, CCPoint(lo.x, hi.y), CCPoint(hi.x, lo.y)};
                    switch (object->m_slopeDirection) {
                    case 0:
                    case 7: tri[1] = hi; break;
                    case 1:
                    case 5: tri[0] = hi; break;
                    case 3:
                    case 6: tri[2] = hi; break;
                    default: break;
                    }
                    addPolygon(out, level, tri.data(), 3, c);
                    return;
                }
                std::array<CCPoint, 4> const quad = {lo, CCPoint(hi.x, lo.y), hi, CCPoint(lo.x, hi.y)};
                addPolygon(out, level, quad.data(), 4, c);
                return;
            }
            auto const own = CCAffineTransformConcat(object->nodeToParentTransform(), level);
            addTree(out, object, own, c, false, object->m_glowSprite, nullptr);
            // Its second sprite usually hangs beside it, not under it.
            if (auto* second = object->m_colorSprite; second && second->getParent() != object)
                addTree(out, second, CCAffineTransformConcat(second->nodeToParentTransform(), level), c, false,
                        nullptr, nullptr);
        }

        template <class Fn>
        void forEachInView(GJBaseGameLayer* pl, Fn&& fn) {
            auto& sections = pl->m_sections;
            auto& sizes = pl->m_sectionSizes;
            for (int i = std::max(pl->m_leftSectionIndex, 0);
                 i <= pl->m_rightSectionIndex && static_cast<size_t>(i) < sections.size(); ++i) {
                auto* column = sections[i];
                auto* columnSizes = static_cast<size_t>(i) < sizes.size() ? sizes[i] : nullptr;
                if (!column || !columnSizes)
                    continue;
                for (int j = std::max(pl->m_bottomSectionIndex, 0);
                     j <= pl->m_topSectionIndex && static_cast<size_t>(j) < column->size(); ++j) {
                    auto* section = column->at(j);
                    if (!section || static_cast<size_t>(j) >= columnSizes->size())
                        continue;
                    int const count = columnSizes->at(j);
                    for (int k = 0; k < count && static_cast<size_t>(k) < section->size(); ++k)
                        if (auto* object = section->at(k))
                            fn(object);
                }
            }
        }

        void collect(PlayLayer* pl, Shapes& shapes, std::vector<Thing>& things) {
            shapes.clear();
            things.clear();
            auto const level = toAncestor(pl->m_objectLayer, pl);
            CCSize const win = CCDirector::get()->getWinSize();
            auto& traj = ::Bot::get()->trajectory();

            struct Pick {
                GameObject* object;
                Kind kind;
                CCRect box;
            };
            static std::vector<Pick> picks;
            picks.clear();
            forEachInView(pl, [&](GameObject* object) {
                Kind const kind = kindOf(object->m_objectType);
                if (kind == Kind::None || object->m_isGroupDisabled || object->m_isDisabled || object->m_isNoTouch ||
                    object == pl->m_anticheatSpike || object == pl->m_player1 || object == pl->m_player2 ||
                    traj.isFakePlayer(static_cast<PlayerObject*>(object)))
                    return;
                if (kind == Kind::Block && object->m_isPassable)
                    return;
                CCRect const box = boxOf(object);
                CCPoint const mid = CCPointApplyAffineTransform(ccp(box.getMidX(), box.getMidY()), level);
                float const reach = (box.size.width + box.size.height) * std::max(level.a * level.a + level.b * level.b, 1.f);
                if (mid.x < -reach || mid.x > win.width + reach || mid.y < -reach || mid.y > win.height + reach)
                    return;
                picks.push_back({object, kind, box});
            });
            // Blocks at the bottom, then portals, pads and orbs, hazards on
            // top, so a hazard on a block isn't hidden in it.
            auto const order = [](Kind k) {
                switch (k) {
                case Kind::Block: return 0;
                case Kind::Portal: return 1;
                case Kind::Pad: return 2;
                case Kind::Orb: return 3;
                default: return 4;
                }
            };
            std::stable_sort(picks.begin(), picks.end(),
                             [&](Pick const& a, Pick const& b) { return order(a.kind) < order(b.kind); });

            for (auto const& p : picks) {
                if (things.size() >= 0xFFF0)
                    break;
                things.push_back({p.object->m_uniqueID, p.kind, p.box.getMidX(), p.box.getMidY(), p.box.size.width,
                                  p.box.size.height});
                addObject(shapes, p.object, p.kind, p.box, level,
                          colorOf(static_cast<uint16_t>(things.size()), p.kind));
            }
            int uid = -1;
            for (auto* player : {pl->m_player1, pl->m_player2}) {
                if (player && player->m_mainLayer && !player->m_isDead && player->isVisible() &&
                    (player == pl->m_player1 || pl->m_gameState.m_isDualMode)) {
                    things.push_back({uid, Kind::Icon, player->m_position.x, player->m_position.y, 30.f, 30.f});
                    addTree(shapes, player->m_mainLayer, toAncestor(player->m_mainLayer, pl),
                            colorOf(static_cast<uint16_t>(things.size()), Kind::Icon), true, player->m_iconGlow,
                            player->m_vehicleGlow);
                }
                --uid;
            }
        }

        // Level units a second, sideways: what the icon has done since the last
        // look, or GD's own speeds when that says nothing (the first look, a
        // teleport, a platformer standing still).
        float speedOf(PlayLayer* pl) {
            static double lastTime = -1.0;
            static float lastX = 0.f;
            double const t = pl->m_gameState.m_levelTime, dt = t - lastTime;
            float const x = pl->m_player1->m_position.x, v = static_cast<float>((x - lastX) / std::max(dt, 1e-4));
            lastTime = t, lastX = x;
            if (dt > 0.0 && dt < 0.5 && std::abs(v) > 120.f && std::abs(v) < 1200.f)
                return v;
            float const s = pl->m_player1->m_playerSpeed;
            float const usual = s < 0.8f ? 251.16f : s < 1.f ? 311.58f : s < 1.2f ? 387.42f : s < 1.45f ? 468.f : 576.f;
            return pl->m_player1->m_isGoingLeft ? -usual : usual;
        }

        // ---------------------------------------------------------------- the GPU's side

        constexpr const char* kShrinkVert = R"(
attribute vec4 a_position;
attribute vec2 a_texCoord;
#ifdef GL_ES
varying mediump vec2 v_texCoord;
#else
varying vec2 v_texCoord;
#endif
void main() {
    gl_Position = a_position;
    v_texCoord = a_texCoord;
}
)";
        // Each small pixel is the mean of 16 spots spread over what it covers.
        constexpr const char* kShrinkFrag = R"(
#ifdef GL_ES
precision mediump float;
#endif
varying vec2 v_texCoord;
uniform sampler2D CC_Texture0;
uniform vec2 u_step;
void main() {
    vec3 sum = vec3(0.0);
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            sum += texture2D(CC_Texture0, v_texCoord + ((vec2(float(i), float(j)) + 0.5) / 4.0 - 0.5) * u_step).rgb;
    gl_FragColor = vec4(sum / 16.0, 1.0);
}
)";
        constexpr const char* kThingVert = R"(
attribute vec4 a_position;
attribute vec2 a_texCoord;
attribute vec4 a_color;
#ifdef GL_ES
varying mediump vec2 v_texCoord;
varying lowp vec4 v_color;
#else
varying vec2 v_texCoord;
varying vec4 v_color;
#endif
void main() {
    gl_Position = CC_MVPMatrix * a_position;
    v_texCoord = a_texCoord;
    v_color = a_color;
}
)";
        constexpr const char* kThingFrag = R"(
#ifdef GL_ES
precision mediump float;
#endif
varying vec2 v_texCoord;
varying vec4 v_color;
uniform sampler2D CC_Texture0;
void main() {
    if (v_texCoord.x > -2.0 && texture2D(CC_Texture0, v_texCoord).a < 0.35)
        discard;
    gl_FragColor = v_color;
}
)";

        // The outline of what's in the texture: wherever a shape ends within
        // u_wide of a pixel, in the shape's color, with a black edge of u_edge
        // more around it.
        constexpr const char* kEdgeFrag = R"(
#ifdef GL_ES
precision mediump float;
#endif
varying vec2 v_texCoord;
uniform sampler2D CC_Texture0;
uniform vec2 u_pixel;
uniform vec2 u_wide;
void main() {
    vec4 here = texture2D(CC_Texture0, v_texCoord);
    float hiIn = here.a, loIn = here.a, hiOut = here.a, loOut = here.a;
    vec3 color = here.rgb * here.a;
    float weight = here.a;
    for (int i = 0; i < 12; i++) {
        float turn = float(i) * 0.5235988;
        vec2 way = vec2(cos(turn), sin(turn)) * u_pixel;
        vec4 a = texture2D(CC_Texture0, v_texCoord + way * u_wide.x);
        float b = texture2D(CC_Texture0, v_texCoord + way * u_wide.y).a;
        hiIn = max(hiIn, a.a);
        loIn = min(loIn, a.a);
        hiOut = max(hiOut, max(a.a, b));
        loOut = min(loOut, min(a.a, b));
        color += a.rgb * a.a;
        weight += a.a;
    }
    if (hiOut - loOut < 0.5)
        discard;
    if (hiIn - loIn < 0.5)
        gl_FragColor = vec4(0.0, 0.0, 0.0, 0.75);
    else
        gl_FragColor = vec4(color / max(weight, 0.001), 1.0);
}
)";

        CCGLProgram* makeProgram(const char* vert, const char* frag) {
            auto* p = new CCGLProgram();
            if (!p->initWithVertexShaderByteArray(vert, frag)) {
                p->release();
                return nullptr;
            }
            p->addAttribute(kCCAttributeNamePosition, kCCVertexAttrib_Position);
            p->addAttribute(kCCAttributeNameTexCoord, kCCVertexAttrib_TexCoords);
            p->addAttribute(kCCAttributeNameColor, kCCVertexAttrib_Color);
            if (!p->link()) {
                p->release();
                return nullptr;
            }
            p->updateUniforms();
            return p;
        }

        // `screen`: for a copy of the screen. OpenGL ES refuses that when the
        // picture has a channel the screen hasn't (alpha, on some phones).
        GLuint makeTexture(int w, int h, GLint filter, [[maybe_unused]] bool screen = false) {
            GLuint tex = 0;
            glGenTextures(1, &tex);
            ccGLBindTexture2D(tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            GLenum kind = GL_RGBA;
#if defined(GEODE_IS_MOBILE)
            if (screen)
                kind = GL_RGB;
#endif
            glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(kind), w, h, 0, kind, GL_UNSIGNED_BYTE, nullptr);
            return tex;
        }

        struct Gpu {
            CCGLProgram* shrink = nullptr;
            GLint step = -1;
            CCGLProgram* thing = nullptr;
            GLuint full = 0;   // the frame as GD drew it
            int fullW = 0, fullH = 0;
            GLuint half = 0, fbo = 0;  // the small picture, and over it the things
            CCGLProgram* edge = nullptr;
            GLint edgePixel = -1, edgeWide = -1;
            GLuint shapes = 0, shapesFbo = 0;  // the things in their colors, as big as the screen
            int shapesW = 0, shapesH = 0;
            int w = 0, h = 0;
            bool failed = false, checked = false;  // checked: the screen can be copied

            void release() {
                CC_SAFE_RELEASE_NULL(shrink);
                CC_SAFE_RELEASE_NULL(thing);
                CC_SAFE_RELEASE_NULL(edge);
                if (shapes)
                    ccGLDeleteTexture(shapes);
                if (shapesFbo)
                    glDeleteFramebuffers(1, &shapesFbo);
                if (full)
                    ccGLDeleteTexture(full);
                if (half)
                    ccGLDeleteTexture(half);
                if (fbo)
                    glDeleteFramebuffers(1, &fbo);
                *this = Gpu{};
            }

            bool ready(int viewW, int viewH) {
                if (failed)
                    return false;
                if (!shrink) {
                    shrink = makeProgram(kShrinkVert, kShrinkFrag);
                    thing = makeProgram(kThingVert, kThingFrag);
                    if (!shrink || !thing) {
                        log::warn("[Visual] the shaders don't compile here: no visual difficulty");
                        release();
                        failed = true;
                        return false;
                    }
                    step = shrink->getUniformLocationForName("u_step");
                }
                if (viewW != fullW || viewH != fullH) {
                    if (full)
                        ccGLDeleteTexture(full);
                    full = makeTexture(viewW, viewH, GL_LINEAR, true);
                    fullW = viewW;
                    fullH = viewH;
                }
                int const wantH = kHeight;
                int const wantW = std::clamp(static_cast<int>(std::lround(double(kHeight) * viewW / viewH)), 64, kMaxWidth);
                if (wantW != w || wantH != h) {
                    if (half)
                        ccGLDeleteTexture(half);
                    if (!fbo)
                        glGenFramebuffers(1, &fbo);
                    half = makeTexture(wantW, wantH * 2, GL_NEAREST);
                    w = wantW;
                    h = wantH;
                    GLint old = 0;
                    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old);
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, half, 0);
                    bool const ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
                    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(old));
                    if (!ok) {
                        log::warn("[Visual] no framebuffer at {}x{}: no visual difficulty", wantW, wantH * 2);
                        release();
                        failed = true;
                        return false;
                    }
                }
                return true;
            }
        };

        Gpu& gpu() {
            static Gpu g;
            return g;
        }

        // What's behind the ground, or the ceiling a ship flies under, isn't
        // there to be seen (the lower half of a pit).
        void drawThings(PlayLayer* pl, Shapes const& shapes, int w, int h, int bottom) {
            auto& g = gpu();
            if (shapes.verts.empty())
                return;
            auto const level = toAncestor(pl->m_objectLayer, pl);
            float const winH = std::max(CCDirector::get()->getWinSize().height, 1.f);
            auto const row = [&](float y) {
                return static_cast<int>(std::lround(CCPointApplyAffineTransform(ccp(0.f, y), level).y / winH * h));
            };
            // As the Hitborders tell (hitborders.cpp, groundFor).
            auto const* p = pl->m_player1;
            bool const corridor = !pl->m_gameState.m_isFreeMode &&
                                  (p->m_isShip || p->m_isBird || p->m_isDart || p->m_isSwing || p->m_isBall || p->m_isSpider ||
                                   pl->m_gameState.m_isDualMode);
            int const low = std::clamp(row(corridor ? pl->getMinPortalY() : 90.f), 0, h);
            int const high = corridor ? std::clamp(row(pl->getMaxPortalY()), low, h) : h;
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, bottom + low, w, std::max(high - low, 0));
            g.thing->use();
            g.thing->setUniformsForBuiltins();
            ccGLEnableVertexAttribs(kCCVertexAttribFlag_PosColorTex);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            auto const* base = shapes.verts.data();
            glVertexAttribPointer(kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &base->x);
            glVertexAttribPointer(kCCVertexAttrib_TexCoords, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &base->u);
            glVertexAttribPointer(kCCVertexAttrib_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), base->c);
            for (auto const& b : shapes.batches) {
                ccGLBindTexture2D(b.tex);
                glDrawArrays(GL_TRIANGLES, b.first, b.count);
            }
            glDisable(GL_SCISSOR_TEST);
        }

    } // namespace

    bool look(PlayLayer* pl, Shot& out) {
        if (!pl || !pl->m_objectLayer || !pl->m_player1)
            return false;
        GLint vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, vp);
        if (vp[2] < 64 || vp[3] < 64)
            return false;
        auto& g = gpu();
        if (!g.ready(vp[2], vp[3]))
            return false;

        static Shapes shapes;
        collect(pl, shapes, out.things);

        GLint oldFbo = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
        GLboolean const scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean const blend = glIsEnabled(GL_BLEND);
        GLfloat clearWas[4] = {0.f, 0.f, 0.f, 0.f};
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clearWas);

        ccGLBindTexture2D(g.full);
        // Whether it works is asked once a level: asking waits for the GPU.
        if (!g.checked)
            for (int i = 0; i < 16 && glGetError() != GL_NO_ERROR; ++i) {
            }
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, vp[0], vp[1], vp[2], vp[3]);
        if (!g.checked) {
            if (GLenum const error = glGetError(); error != GL_NO_ERROR) {
                log::warn("[Visual] the screen can't be copied here (GL error {:#x}): no visual difficulty", error);
                g.release();
                g.failed = true;
                return false;
            }
            g.checked = true;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, g.fbo);
        if (scissor)
            glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glViewport(0, 0, g.w, g.h * 2);
        glClear(GL_COLOR_BUFFER_BIT);

        // The picture, in the lower half.
        glViewport(0, 0, g.w, g.h);
        g.shrink->use();
        g.shrink->setUniformsForBuiltins();
        g.shrink->setUniformLocationWith2f(g.step, 1.f / g.w, 1.f / g.h);
        ccGLEnableVertexAttribs(kCCVertexAttribFlag_Position | kCCVertexAttribFlag_TexCoords);
        static GLfloat const kQuad[] = {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
        static GLfloat const kUv[] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f};
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexAttribPointer(kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
        glVertexAttribPointer(kCCVertexAttrib_TexCoords, 2, GL_FLOAT, GL_FALSE, 0, kUv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        // The things, in the upper half, seen from the same place.
        glViewport(0, g.h, g.w, g.h);
        GLint scissorBox[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
        drawThings(pl, shapes, g.w, g.h, g.h);
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);

        static std::vector<uint8_t> raw;
        raw.resize(static_cast<size_t>(g.w) * g.h * 2 * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, g.w, g.h * 2, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());

        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        if (scissor)
            glEnable(GL_SCISSOR_TEST);
        if (blend)
            glEnable(GL_BLEND);
        glClearColor(clearWas[0], clearWas[1], clearWas[2], clearWas[3]);

        out.w = g.w;
        out.h = g.h;
        out.rgba.resize(static_cast<size_t>(g.w) * g.h * 4);
        out.ids.resize(static_cast<size_t>(g.w) * g.h);
        size_t const row = static_cast<size_t>(g.w) * 4;
        for (int y = 0; y < g.h; ++y) {  // GL's rows start at the bottom
            std::copy_n(raw.data() + row * (g.h - 1 - y), row, out.rgba.data() + row * y);
            auto const* from = raw.data() + row * (2 * g.h - 1 - y);
            auto* to = out.ids.data() + static_cast<size_t>(g.w) * y;
            for (int x = 0; x < g.w; ++x)
                to[x] = from[x * 4 + 3] ? static_cast<uint16_t>(from[x * 4] | (from[x * 4 + 1] << 8)) : 0;
        }

        auto* gb = GucciEngine::get();
        out.tick = gb->updater.getFrame();
        out.seconds = pl->m_gameState.m_levelTime;
        out.percent = pl->getCurrentPercent();
        auto const level = toAncestor(pl->m_objectLayer, pl);
        CCSize const win = CCDirector::get()->getWinSize();
        out.unit = std::sqrt(level.a * level.a + level.b * level.b) * g.h / std::max(win.height, 1.f);
        float const wide = g.w / std::max(win.width, 1.f), high = g.h / std::max(win.height, 1.f);
        auto const where = [&](PlayerObject* p) {
            CCPoint const seen = CCPointApplyAffineTransform(p->m_position, level);
            return Shot::At{p->m_position.x, p->m_position.y, seen.x * wide, g.h - seen.y * high, true};
        };
        out.icon[0] = where(pl->m_player1);
        out.icon[1] = pl->m_player2 && pl->m_gameState.m_isDualMode ? where(pl->m_player2) : Shot::At{};
        out.iconX = out.icon[0].px;
        out.iconY = out.icon[0].py;
        out.speed = speedOf(pl) * level.a * wide;
        return true;
    }

    bool outlines(PlayLayer* pl, ColorFor const& color, float wide, std::vector<OnScreen>& seen) {
        seen.clear();
        if (!pl || !pl->m_objectLayer || !pl->m_player1)
            return false;
        GLint vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, vp);
        if (vp[2] < 64 || vp[3] < 64)
            return false;
        auto& g = gpu();
        if (!g.ready(vp[2], vp[3]))
            return false;

        static Shapes shapes;
        static std::vector<Thing> things;
        collect(pl, shapes, things);
        auto const level = toAncestor(pl->m_objectLayer, pl);
        CCSize const win = CCDirector::get()->getWinSize();
        static std::vector<uint32_t> colors;
        colors.assign(things.size() + 1, 0u);
        for (size_t i = 0; i < things.size(); ++i) {
            auto const& t = things[i];
            colors[i + 1] = color(t.uid, t.kind);
            CCPoint const mid = CCPointApplyAffineTransform(ccp(t.x, t.y), level);
            float const sx = std::sqrt(level.a * level.a + level.b * level.b) * 0.5f;
            seen.push_back({t.uid, t.kind, (mid.x - t.w * sx) / win.width, 1.f - (mid.y + t.h * sx) / win.height,
                            (mid.x + t.w * sx) / win.width, 1.f - (mid.y - t.h * sx) / win.height});
        }
        if (wide <= 0.f)
            return true;
        for (auto& v : shapes.verts) {
            uint32_t const c = colors[std::min<size_t>(v.c[0] | (v.c[1] << 8), things.size())];
            v.c[0] = c & 0xFF, v.c[1] = (c >> 8) & 0xFF, v.c[2] = (c >> 16) & 0xFF, v.c[3] = c >> 24 ? 255 : 0;
        }

        GLint oldFbo = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
        if (!g.edge) {
            g.edge = makeProgram(kShrinkVert, kEdgeFrag);
            if (!g.edge)
                return false;
            g.edgePixel = g.edge->getUniformLocationForName("u_pixel");
            g.edgeWide = g.edge->getUniformLocationForName("u_wide");
        }
        if (g.shapesW != vp[2] || g.shapesH != vp[3]) {
            if (g.shapes)
                ccGLDeleteTexture(g.shapes);
            if (!g.shapesFbo)
                glGenFramebuffers(1, &g.shapesFbo);
            g.shapes = makeTexture(vp[2], vp[3], GL_LINEAR);
            g.shapesW = vp[2], g.shapesH = vp[3];
            glBindFramebuffer(GL_FRAMEBUFFER, g.shapesFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.shapes, 0);
            bool const ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
            if (!ok) {
                g.shapesW = 0;
                return false;
            }
        }
        GLboolean const scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLfloat clearWas[4] = {0.f, 0.f, 0.f, 0.f};
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clearWas);
        glBindFramebuffer(GL_FRAMEBUFFER, g.shapesFbo);
        if (scissor)
            glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glViewport(0, 0, vp[2], vp[3]);
        glClear(GL_COLOR_BUFFER_BIT);
        GLint scissorBox[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
        drawThings(pl, shapes, vp[2], vp[3], 0);
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);

        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
        glViewport(vp[0], vp[1], vp[2], vp[3]);
        glEnable(GL_BLEND);
        ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        g.edge->use();
        g.edge->setUniformLocationWith2f(g.edgePixel, 1.f / vp[2], 1.f / vp[3]);
        g.edge->setUniformLocationWith2f(g.edgeWide, wide, wide * 1.8f);
        ccGLBindTexture2D(g.shapes);
        ccGLEnableVertexAttribs(kCCVertexAttribFlag_Position | kCCVertexAttribFlag_TexCoords);
        static GLfloat const kQuad[] = {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
        static GLfloat const kUv[] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f};
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glVertexAttribPointer(kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
        glVertexAttribPointer(kCCVertexAttrib_TexCoords, 2, GL_FLOAT, GL_FALSE, 0, kUv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (scissor)
            glEnable(GL_SCISSOR_TEST);
        glClearColor(clearWas[0], clearWas[1], clearWas[2], clearWas[3]);
        return true;
    }

    int sideHit(GameObject* object, PlayerObject* player) {
        if (!player || kindOf(object->m_objectType) != Kind::Block || object->m_objectType == GameObjectType::Slope)
            return Hit::kWhole;
        // The side it's the least past.
        CCRect const box = boxOf(object), icon = boxOf(player);
        float const past[] = {box.getMaxY() - icon.getMinY(), icon.getMaxY() - box.getMinY(),
                              icon.getMaxX() - box.getMinX(), box.getMaxX() - icon.getMinX()};
        return static_cast<int>(std::min_element(std::begin(past), std::end(past)) - std::begin(past));
    }

    void release() {
        gpu().release();
    }

} // namespace gucci::visual::eyes
