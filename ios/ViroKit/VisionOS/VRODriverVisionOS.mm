// VRODriverVisionOS.mm
// ViroKit — visionOS

#include "VRODriverVisionOS.h"
#if VRO_METAL

#include "VRORenderTargetMetal.h"
#include "VROMetalPostProcess.h"
#include "VROShaderProgram.h"
#include "VROTypefaceiOS.h"
#include "VROTypefaceCollection.h"
#include "VROStringUtil.h"
#include "VROTextureSubstrateMetal.h"
#include "VROLog.h"
#include "VROLight.h"
#include "VROSharedStructures.h"
#include "VROData.h"
#include "VROAudioPlayeriOS.h"
#include "VROAudioPlayerStreamiOS.h"
#include "VROSoundApple.h"
#include "VROSoundEngineApple.h"

// ── Constructor ──────────────────────────────────────────────────────────────

VRODriverVisionOS::VRODriverVisionOS(id <MTLDevice> device)
    : VRODriverMetal(device), _soundEngine(VROSoundEngineApple::create())
{
    // CompositorServices pixel formats (matching ViroImmersiveSpace.swift LayerConfiguration)
    setColorPixelFormat(MTLPixelFormatBGRA8Unorm_sRGB);
    setDepthPixelFormat(MTLPixelFormatDepth32Float);
    setSampleCount(1);

    _displayTarget = std::make_shared<VRORenderTargetMetal>();
    _displayTarget->setRenderPassHost(this);
}

// ── Active encoder ────────────────────────────────────────────────────────────

void VRODriverVisionOS::setFrameTimingEnabled(bool enabled) {
    if (enabled && !_frameTimer) {
        _frameTimer = std::unique_ptr<VROMetalFrameTimer>(new VROMetalFrameTimer(getDevice()));
        pinfo("VRODriverVisionOS: frame timing enabled (per-pass GPU timing %s)",
              _frameTimer->supportsPassTiming() ? "available" : "unavailable");
    } else if (!enabled) {
        _frameTimer.reset();
    }
}

void VRODriverVisionOS::setFrameCommandBuffer(id <MTLCommandBuffer> commandBuffer) {
    _frameCommandBuffer = commandBuffer;
}

void VRODriverVisionOS::beginDisplayPass(MTLRenderPassDescriptor *descriptor) {
    _displayTarget->setDisplayPass(descriptor);
    // Nothing is bound until the base render pass binds its output target, so a
    // stale binding from the previous eye must not suppress that bind().
    _boundTarget = nullptr;
}

void VRODriverVisionOS::endDisplayPass() {
    _displayTarget->endDisplayPass();
    _boundTarget = nullptr;
}

// ── VROMetalRenderPassHost ────────────────────────────────────────────────────

std::shared_ptr<VRODriver> VRODriverVisionOS::getRenderPassDriver() {
    return std::static_pointer_cast<VRODriver>(shared_from_this());
}

void VRODriverVisionOS::installDefaultLightingFallback(float ambient,
                                                       float directionX,
                                                       float directionY,
                                                       float directionZ) {
    VROSceneLightingUniforms uniforms = {};
    uniforms.ambient_light_color = (vector_float3){ ambient, ambient, ambient };
    uniforms.num_lights = 1;
    uniforms.lights[0].type = (int) VROLightType::Directional;
    uniforms.lights[0].color = (vector_float3){ 1.0f, 1.0f, 1.0f };
    uniforms.lights[0].direction = (vector_float3){ directionX, directionY, directionZ };
    uniforms.lights[0].attenuation_falloff_exp = 1.0f;

    // -1 means "casts no shadow". Zero would point at slice 0 of the shadow map and
    // make every fragment sample a map that was never rendered.
    for (int i = 0; i < 8; i++) {
        uniforms.lights[i].shadow_map_index = -1;
    }

    setFallbackUniformBytes(4, &uniforms, sizeof(uniforms));
}

void VRODriverVisionOS::setFallbackUniformBytes(int bufferIndex, const void *bytes, size_t length) {
    if (!bytes || length == 0) {
        _fallbackUniformIndex = -1;
        _fallbackUniformBytes.clear();
        return;
    }
    _fallbackUniformIndex = bufferIndex;
    _fallbackUniformBytes.assign((const uint8_t *)bytes, (const uint8_t *)bytes + length);
}

void VRODriverVisionOS::onRenderTargetEncoderBegan(id <MTLRenderCommandEncoder> encoder) {
    _openEncoder = encoder;
    VRODriverMetal::setActiveEncoder(encoder);

    if (encoder && _fallbackUniformIndex >= 0 && !_fallbackUniformBytes.empty()) {
        [encoder setVertexBytes:_fallbackUniformBytes.data()
                         length:_fallbackUniformBytes.size()
                        atIndex:_fallbackUniformIndex];
        [encoder setFragmentBytes:_fallbackUniformBytes.data()
                           length:_fallbackUniformBytes.size()
                          atIndex:_fallbackUniformIndex];
    }
}

void VRODriverVisionOS::endActiveEncoder() {
    if (!_openEncoder) {
        return;
    }
    [_openEncoder endEncoding];
    _openEncoder = nil;
    VRODriverMetal::setActiveEncoder(nil);
}

// ── Render target management ──────────────────────────────────────────────────

bool VRODriverVisionOS::bindRenderTarget(std::shared_ptr<VRORenderTarget> target,
                                          VRORenderTargetUnbindOp unbindOp) {
    if (!target) {
        return false;
    }
    if (unbindOp == VRORenderTargetUnbindOp::Invalidate && _boundTarget) {
        _boundTarget->invalidate();
    }
    // Already bound and writing to the same face / slice / mip: nothing to do. A changed
    // selection still needs a fresh encoder, which is how the six faces of a cubemap get
    // rendered one after another into the same target.
    VRORenderTargetMetal *metalTarget = dynamic_cast<VRORenderTargetMetal *>(target.get());
    if (_boundTarget == target && !(metalTarget && metalTarget->needsRebind())) {
        return false;
    }
    target->bind();
    _boundTarget = target;
    return true;
}

void VRODriverVisionOS::unbindRenderTarget() {
    endActiveEncoder();
    _boundTarget = nullptr;
}

std::shared_ptr<VRORenderTarget> VRODriverVisionOS::newRenderTarget(
    VRORenderTargetType type,
    int numAttachments,
    int numImages,
    bool enableMipmaps,
    bool needsDepthStencil)
{
    return std::make_shared<VRORenderTargetMetal>(type, numAttachments, numImages,
                                                  enableMipmaps, needsDepthStencil,
                                                  getDevice(), this);
}

// ── Post-process ──────────────────────────────────────────────────────────────

id <MTLLibrary> VRODriverVisionOS::postProcessLibrary() {
    if (_postProcessLibrary) {
        return _postProcessLibrary;
    }
    id <MTLLibrary> library = getLibrary();
    if (library) {
        _postProcessLibrary = [library retain];
        return _postProcessLibrary;
    }
    // No precompiled metallib in the bundle (the common case when ViroKit ships as a
    // static library and the host app does not compile Shaders.metal). Fall back to
    // the shader source staged alongside it.
    const std::string &source = getLibrarySource();
    if (source.empty()) {
        pinfo("VRODriverVisionOS: no Metal library and no shader source — post-processing unavailable");
        return nil;
    }
    NSError *error = nil;
    _postProcessLibrary =
        [[getDevice() newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()]
                                  options:nil
                                    error:&error] retain];
    if (!_postProcessLibrary) {
        pinfo("VRODriverVisionOS: post-process library compile failed: %s",
              error ? [[error localizedDescription] UTF8String] : "unknown");
    }
    return _postProcessLibrary;
}

std::shared_ptr<VROImagePostProcess> VRODriverVisionOS::newImagePostProcess(
    std::shared_ptr<VROShaderProgram> program)
{
    if (!program || program->getName().empty()) {
        pinfo("VRODriverVisionOS: newImagePostProcess called with no resolved MSL function");
        return nullptr;
    }
    return newMetalPostProcess(program->getName());
}

std::shared_ptr<VROImagePostProcess> VRODriverVisionOS::newMetalPostProcess(
    const std::string &fragmentFunction)
{
    std::shared_ptr<VROMetalPostProcess> postProcess =
        std::make_shared<VROMetalPostProcess>(getDevice(), postProcessLibrary(),
                                              fragmentFunction, this);
    if (!postProcess->isValid()) {
        return nullptr;
    }
    return postProcess;
}

// ── Texture substrate ─────────────────────────────────────────────────────────

VROTextureSubstrate *VRODriverVisionOS::newTextureSubstrate(
    VROTextureType type,
    VROTextureFormat format,
    VROTextureInternalFormat internalFormat,
    bool sRGB,
    VROMipmapMode mipmapMode,
    std::vector<std::shared_ptr<VROData>> &data,
    int width, int height,
    std::vector<uint32_t> mipSizes,
    VROWrapMode wrapS, VROWrapMode wrapT,
    VROFilterMode minFilter, VROFilterMode magFilter, VROFilterMode mipFilter)
{
    if (data.empty() || !data[0]) {
        pinfo("VRODriverVisionOS: newTextureSubstrate called with no data");
        return nullptr;
    }
    // Use the first mip level.  VROTextureSubstrateMetal will upload the raw
    // bytes to a Metal texture with the specified dimensions.
    // shared_from_this() returns shared_ptr<VRODriverVisionOS>; upcast to VRODriver
    // before passing so the lvalue reference binds correctly.
    //
    // sRGB is passed through: this driver shades in linear space (see
    // getColorRenderingMode) into a *_sRGB drawable that encodes on write, so an
    // sRGB colour texture has to decode on sample. Without it the texture's
    // already-encoded values were encoded a second time and came out washed out.
    std::shared_ptr<VRODriver> driverPtr = std::static_pointer_cast<VRODriver>(shared_from_this());
    VROTextureSubstrateMetal *substrate =
        new VROTextureSubstrateMetal(type, format, data[0], width, height, driverPtr, sRGB);
    // The texture's own wrap and filter modes, as GL applies them.
    substrate->setSamplerModes(wrapS, wrapT, minFilter, magFilter, mipFilter);
    return substrate;
}

// ── Typeface ──────────────────────────────────────────────────────────────────

std::shared_ptr<VROTypefaceCollection> VRODriverVisionOS::newTypefaceCollection(
    std::string typefaceNames, int size, VROFontStyle style, VROFontWeight weight)
{
    if (_freetype == nullptr) {
        if (FT_Init_FreeType(&_freetype)) {
            pinfo("VRODriverVisionOS: could not initialise freetype — text will not render");
            return nullptr;
        }
    }

    std::shared_ptr<VRODriver> driver = std::static_pointer_cast<VRODriver>(shared_from_this());

    std::vector<std::shared_ptr<VROTypeface>> typefaces;
    for (const std::string &name : VROStringUtil::split(typefaceNames, ",", true)) {
        std::shared_ptr<VROTypeface> typeface =
            std::make_shared<VROTypefaceiOS>(VROStringUtil::trim(name), size, style, weight, driver);
        typeface->loadFace();
        typefaces.push_back(typeface);
    }
    return std::make_shared<VROTypefaceCollection>(typefaces);
}

// ── Sound ─────────────────────────────────────────────────────────────────────

std::shared_ptr<VROSound> VRODriverVisionOS::newSound(std::shared_ptr<VROSoundData> data, VROSoundType type) {
    return VROSoundApple::create(data, _soundEngine, type);
}

std::shared_ptr<VROSound> VRODriverVisionOS::newSound(std::string resource, VROResourceType resourceType,
                                                      VROSoundType type) {
    return VROSoundApple::create(resource, resourceType, _soundEngine, type);
}

bool VRODriverVisionOS::playSoundOneShot(std::shared_ptr<VROSoundData> data, VROSoundType type,
                                         VROVector3f position, float volume, VROSoundRolloffModel rolloffModel,
                                         float minDistance, float maxDistance) {
    return _soundEngine->playOneShot(data, type, position, volume, rolloffModel, minDistance, maxDistance);
}

std::shared_ptr<VROAudioPlayer> VRODriverVisionOS::newAudioPlayer(std::shared_ptr<VROSoundData> data) {
    return std::make_shared<VROAudioPlayeriOS>(data);
}

std::shared_ptr<VROAudioPlayer> VRODriverVisionOS::newAudioPlayer(std::string path, bool isLocal) {
    return std::make_shared<VROAudioPlayeriOS>(path, isLocal);
}

std::shared_ptr<VROAudioPlayer> VRODriverVisionOS::newStreamingAudioPlayer() {
    return std::make_shared<VROAudioPlayerStreamiOS>();
}

void VRODriverVisionOS::setSoundRoom(float sizeX, float sizeY, float sizeZ, std::string wallMaterial,
                                     std::string ceilingMaterial, std::string floorMaterial) {
    _soundEngine->setRoom(sizeX, sizeY, sizeZ, wallMaterial, ceilingMaterial, floorMaterial);
}

void VRODriverVisionOS::willRenderFrame(const VRORenderContext &context) {
    VRODriverMetal::willRenderFrame(context);
    _soundEngine->updateListener(context);
}

void VRODriverVisionOS::pause() {
    VRODriverMetal::pause();
    _soundEngine->pause();
}

void VRODriverVisionOS::resume() {
    VRODriverMetal::resume();
    _soundEngine->resume();
}

#endif  // VRO_METAL
