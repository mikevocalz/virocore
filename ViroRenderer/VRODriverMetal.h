//
//  VRODriverMetal.h
//  ViroRenderer
//
//  Created by Raj Advani on 10/13/15.
//  Copyright © 2015 Viro Media. All rights reserved.
//
//  Permission is hereby granted, free of charge, to any person obtaining
//  a copy of this software and associated documentation files (the
//  "Software"), to deal in the Software without restriction, including
//  without limitation the rights to use, copy, modify, merge, publish,
//  distribute, sublicense, and/or sell copies of the Software, and to
//  permit persons to whom the Software is furnished to do so, subject to
//  the following conditions:
//
//  The above copyright notice and this permission notice shall be included
//  in all copies or substantial portions of the Software.
//
//  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
//  EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
//  MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
//  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
//  CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
//  TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
//  SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#ifndef VRORenderContextMetal_h
#define VRORenderContextMetal_h

#include "VRODefines.h"
#if VRO_METAL

#include <stdio.h>
#include <Metal/Metal.h>
#include <MetalKit/MetalKit.h>
#include "VRODriver.h"
#include "VRORenderTarget.h"
#include "VROMatrix4f.h"
#include <memory>
#include "VROGeometrySubstrateMetal.h"
#include "VROMaterialSubstrateMetal.h"
#include "VROTextureSubstrateMetal.h"
#include "VROFrameScheduler.h"
#include "VROVideoTextureCacheMetal.h"

/*
 Driver for Metal.
 */
class VRODriverMetal : public VRODriver {

public:

    VRODriverMetal(id <MTLDevice> device) {
        _device = device;
        _commandQueue = [device newCommandQueue];
        _scheduler = std::make_shared<VROFrameScheduler>();
        _colorPixelFormat = MTLPixelFormatBGRA8Unorm_sRGB;
        _depthPixelFormat = MTLPixelFormatDepth32Float;
        _sampleCount = 1;
        _activeEncoder = nil;

        // Try the named ViroKit bundle first (iOS/macOS dynamic framework).
        // Fall back to newDefaultLibrary for static-library deployments (visionOS).
        NSBundle *bundle = [NSBundle bundleWithIdentifier:@"com.viro.ViroKit"];
        NSURL *shadersURL = bundle ? [bundle URLForResource:@"default" withExtension:@"metallib"] : nil;
        if (shadersURL) {
            _library = [device newLibraryWithURL:shadersURL error:nil];
        }
        if (!_library) {
            _library = [device newDefaultLibrary];
        }

        // Try the named ViroKit bundle first, then fall back to the host app's main bundle.
        // The main-bundle fallback covers static-library deployments (visionOS xcframework)
        // where there is no separate ViroKit bundle. The source is bundled as
        // ViroShadersSource.txt (a copy of Shaders.metal) to avoid a duplicate-task conflict
        // when the host app also compiles Shaders.metal in its Sources build phase.
        NSString *shadersSrcPath = bundle ? [bundle pathForResource:@"Shaders" ofType:@"metal"] : nil;
        if (!shadersSrcPath) {
            shadersSrcPath = [[NSBundle mainBundle] pathForResource:@"ViroShadersSource" ofType:@"txt"];
        }
        if (shadersSrcPath) {
            NSLog(@"VRODriverMetal: Found shaders at %@, loading source", shadersSrcPath);
            _librarySource = std::string([[NSString stringWithContentsOfFile:shadersSrcPath encoding:NSUTF8StringEncoding error:nil] UTF8String]);
            NSLog(@"VRODriverMetal: Loaded %lu bytes of shader source", _librarySource.length());
        } else {
            NSLog(@"VRODriverMetal: Warning! Could not find Shaders.metal in ViroKit bundle or main bundle");
        }

        // Last resort: build the library from that source.
        //
        // This is the normal path when ViroKit is consumed as a static-library pod, which is how
        // visionOS ships it. There is no ViroKit bundle to hold a .metallib, and the app's own
        // default.metallib is built only from .metal files in the app target — a pod contributes
        // none. Both lookups above therefore come back nil, and without a library every pipeline
        // state is nil and the renderer silently skips every draw call.
        //
        // Compiling here costs one shader compile at startup and, unlike a prebuilt .metallib,
        // needs no separate artifact per SDK for device and simulator.
        if (!_library && !_librarySource.empty()) {
            NSLog(@"VRODriverMetal: No prebuilt library found, compiling from source");
            _library = newLibraryWithSource(_librarySource);
            if (!_library) {
                NSLog(@"VRODriverMetal: Error! Failed to compile the shader library from source — nothing will render");
            }
        }
    }

    // Metal frame lifecycle is driven by the host's command buffer, so these hooks have
    // no driver state to reset. VRORenderer::endFrame processes the frame scheduler just
    // before didRenderFrame; processing it again here would count each starved frame twice.
    void willRenderFrame(const VRORenderContext &) override {}
    void didRenderFrame(const VROFrameTimer &, const VRORenderContext &) override {}
    void willRenderEye(const VRORenderContext &) override {}
    void didRenderEye(const VRORenderContext &) override {}
    void pause() override { _paused = true; }
    void resume() override { _paused = false; }
    void readGPUType() override { _gpuType = VROGPUType::Normal; }
    VROGPUType getGPUType() override { return _gpuType; }
    void readDisplayFramebuffer() override {}
    // Texture units are a GL binding concept; Metal textures are bound by material slots.
    void setActiveTextureUnit(int) override {}
    void bindTexture(int, int) override {}
    void bindTexture(int, int, int) override {}
    // Recorded only. Nothing reads these yet, so the depth, stencil and colour mask calls do
    // not change what is drawn: VROGeometrySubstrateMetal builds its depth-stencil and
    // pipeline state from the material. Shadow and portal passes need them consumed there.
    void setDepthWritingEnabled(bool enabled) override { _depthWriteEnabled = enabled; }
    void setDepthReadingEnabled(bool enabled) override { _depthReadEnabled = enabled; }
    void setStencilTestEnabled(bool enabled) override { _stencilTestEnabled = enabled; }
    void setCullMode(VROCullMode cullMode) override {
        if (!_activeEncoder) return;
        [_activeEncoder setFrontFacingWinding:MTLWindingCounterClockwise];
        switch (cullMode) {
            case VROCullMode::None:  [_activeEncoder setCullMode:MTLCullModeNone]; break;
            case VROCullMode::Back:  [_activeEncoder setCullMode:MTLCullModeBack]; break;
            case VROCullMode::Front: [_activeEncoder setCullMode:MTLCullModeFront]; break;
        }
    }
    void setRenderTargetColorWritingMask(VROColorMask mask) override { _renderTargetColorMask = mask; }
    void setMaterialColorWritingMask(VROColorMask mask) override { _materialColorMask = mask; }
    void bindShader(std::shared_ptr<VROShaderProgram> program) override { _boundShader = program; }
    void unbindShader() override { _boundShader.reset(); }
    bool bindRenderTarget(std::shared_ptr<VRORenderTarget> target, VRORenderTargetUnbindOp unbindOp) override {
        if (!target || _renderTarget == target) return false;
        if (_renderTarget && unbindOp == VRORenderTargetUnbindOp::Invalidate) _renderTarget->invalidate();
        target->bind();
        _renderTarget = target;
        return true;
    }
    void unbindRenderTarget() override {
        _renderTarget.reset();
        _activeEncoder = nil;
    }
    VROColorRenderingMode getColorRenderingMode() override { return _colorRenderingMode; }
    void setHasSoftwareGammaPass(bool softwareGamma) override { _softwareGammaPass = softwareGamma; }
    bool hasSoftwareGammaPass() const override { return _softwareGammaPass; }
    bool isBloomSupported() override { return _bloomSupported; }
    std::shared_ptr<VRORenderTarget> newRenderTarget(VRORenderTargetType type, int numAttachments, int numImages,
                                                     bool enableMipmaps, bool needsDepthStencil) override {
        return nullptr;
    }
    std::shared_ptr<VROVertexBuffer> newVertexBuffer(std::shared_ptr<VROData> data) override {
        return nullptr;
    }
    std::shared_ptr<VRORenderTarget> getDisplay() override { return nullptr; }
    std::shared_ptr<VROImagePostProcess> newImagePostProcess(std::shared_ptr<VROShaderProgram> shader) override {
        return nullptr;
    }
    VROTextureSubstrate *newTextureSubstrate(VROTextureType type,
                                              VROTextureFormat format,
                                              VROTextureInternalFormat internalFormat, bool sRGB,
                                              VROMipmapMode mipmapMode,
                                              std::vector<std::shared_ptr<VROData>> &data,
                                              int width, int height, std::vector<uint32_t> mipSizes,
                                              VROWrapMode wrapS, VROWrapMode wrapT,
                                              VROFilterMode minFilter, VROFilterMode magFilter, VROFilterMode mipFilter) override {
        // The data constructor uploads one 2D image and aborts on any other type. Return
        // no substrate instead of reading an empty vector or aborting on a cube map.
        if (data.empty() || type != VROTextureType::Texture2D) {
            return nullptr;
        }
        std::shared_ptr<VRODriver> self(static_cast<VRODriver *>(this), [](VRODriver *) {});
        VROTextureSubstrateMetal *substrate =
            new VROTextureSubstrateMetal(type, format, data.front(), width, height, self);
        substrate->setSamplerModes(wrapS, wrapT, minFilter, magFilter, mipFilter);
        return substrate;
    }
    std::shared_ptr<VROSound> newSound(std::shared_ptr<VROSoundData> data, VROSoundType type) override { return nullptr; }
    std::shared_ptr<VROAudioPlayer> newAudioPlayer(std::shared_ptr<VROSoundData> data) override { return nullptr; }
    std::shared_ptr<VROTypefaceCollection> newTypefaceCollection(std::string typefaces, int size, VROFontStyle style, VROFontWeight weight) override {
        return nullptr;
    }
    void setSoundRoom(float sizeX, float sizeY, float sizeZ, std::string wallMaterial,
                      std::string ceilingMaterial, std::string floorMaterial) override {}
    void setBlendingMode(VROBlendMode mode) override {}
    std::shared_ptr<VROFrameScheduler> getFrameScheduler() override { return _scheduler; }
    void *getGraphicsContext() override { return nullptr; }

    void setRenderTarget(std::shared_ptr<VRORenderTarget> renderTarget) {
        _renderTarget = renderTarget;
    }

    // ── Metal pixel format / sample count ─────────────────────────────────────
    // Set by VRODriverVisionOS (or VROViewMetal) before the first frame.

    void setColorPixelFormat(MTLPixelFormat format) { _colorPixelFormat = format; }
    MTLPixelFormat getColorPixelFormat() const { return _colorPixelFormat; }

    void setDepthPixelFormat(MTLPixelFormat format) { _depthPixelFormat = format; }
    MTLPixelFormat getDepthPixelFormat() const { return _depthPixelFormat; }

    // Stencil pixel format — MTLPixelFormatInvalid (0) when there is no stencil
    // attachment (e.g. visionOS POC).  Set to a combined depth+stencil format
    // (e.g. MTLPixelFormatDepth32Float_Stencil8) on platforms that use stencil.
    void setStencilPixelFormat(MTLPixelFormat format) { _stencilPixelFormat = format; }
    MTLPixelFormat getStencilPixelFormat() const { return _stencilPixelFormat; }

    void setSampleCount(int count) { _sampleCount = count; }
    int  getSampleCount()  const   { return _sampleCount; }

    // ── Active render encoder ─────────────────────────────────────────────────
    // Must be set by the platform render loop before each eye render call.

    virtual void setActiveEncoder(id <MTLRenderCommandEncoder> encoder) {
        _activeEncoder = encoder;
    }
    id <MTLRenderCommandEncoder> getActiveEncoder() const { return _activeEncoder; }

    // ── Metal device / queue / library ────────────────────────────────────────

    id <MTLDevice> getDevice() const {
        return _device;
    }
    id <MTLCommandQueue> getCommandQueue() const {
        return _commandQueue;
    }
    id <MTLLibrary> getLibrary() const {
        return _library;
    }

    std::string getLibrarySource() const {
        return _librarySource;
    }

    id <MTLLibrary> newLibraryWithSource(std::string source) {
        NSError *error = nil;
        id <MTLLibrary> library = [_device newLibraryWithSource:[NSString stringWithUTF8String:source.c_str()]
                                                       options:nil
                                                         error:&error];
        if (!library) {
            NSLog(@"Failed to compile shader library: %@", error);
        }
        return library;
    }

    std::shared_ptr<VRORenderTarget> getRenderTarget() override {
        return _renderTarget;
    }

    // ── VRODriver substrate factories ─────────────────────────────────────────

    VROGeometrySubstrate *newGeometrySubstrate(const VROGeometry &geometry) override {
        return new VROGeometrySubstrateMetal(geometry, *this);
    }

    VROMaterialSubstrate *newMaterialSubstrate(VROMaterial &material) override {
        return new VROMaterialSubstrateMetal(material, *this);
    }

    // Non-virtual helpers used by iOS VROViewMetal (not the VRODriver virtual overload).
    VROTextureSubstrate *newTextureSubstrateMetal(VROTextureType type, std::vector<std::shared_ptr<VROImage>> &images) {
        std::shared_ptr<VRODriver> self(static_cast<VRODriver *>(this), [](VRODriver *) {});
        return new VROTextureSubstrateMetal(type, images, self);
    }

    VROTextureSubstrate *newTextureSubstrateMetal(VROTextureType type, VROTextureFormat format,
                                                  std::shared_ptr<VROData> data, int width, int height) {
        std::shared_ptr<VRODriver> self(static_cast<VRODriver *>(this), [](VRODriver *) {});
        return new VROTextureSubstrateMetal(type, format, data, width, height, self);
    }

    std::shared_ptr<VROVideoTextureCache> newVideoTextureCache() override {
        return std::make_shared<VROVideoTextureCacheMetal>(_device);
    }

    // Sound / audio / typeface — no-op in the Metal base driver.
    // iOS callers use VRODriverOpenGLiOS; visionOS callers override in VRODriverVisionOS.

    std::shared_ptr<VROSound> newSound(std::string resource, VROResourceType resourceType, VROSoundType type) override {
        return nullptr;
    }
    std::shared_ptr<VROAudioPlayer> newAudioPlayer(std::string path, bool isLocal) override {
        return nullptr;
    }

private:

    id <MTLDevice> _device;
    id <MTLCommandQueue> _commandQueue;
    // Initialised here, not just in the constructor body: the constructor only assigns it inside
    // `if (shadersURL)`, and on visionOS there is no ViroKit bundle, so that branch never runs.
    // The `if (!_library)` fallback then read uninitialised memory. When that memory happened to
    // have the high bit set the runtime took it for a tagged pointer — retain is a no-op on
    // those, so it survived until the first real message and died as
    // "-[NSTaggedPointerString newFunctionWithName:]".
    id <MTLLibrary> _library = nil;
    std::string _librarySource;
    std::shared_ptr<VROFrameScheduler> _scheduler;

    MTLPixelFormat _colorPixelFormat;
    MTLPixelFormat _depthPixelFormat;
    MTLPixelFormat _stencilPixelFormat = MTLPixelFormatInvalid;
    int _sampleCount;
    id <MTLRenderCommandEncoder> _activeEncoder;

    std::shared_ptr<VRORenderTarget> _renderTarget;
    VROGPUType _gpuType = VROGPUType::Normal;
    VROColorRenderingMode _colorRenderingMode = VROColorRenderingMode::NonLinear;
    bool _paused = false;
    bool _depthWriteEnabled = true;
    bool _depthReadEnabled = true;
    bool _stencilTestEnabled = false;
    bool _softwareGammaPass = false;
    bool _bloomSupported = false;
    VROColorMask _renderTargetColorMask = VROColorMaskAll;
    VROColorMask _materialColorMask = VROColorMaskAll;
    std::shared_ptr<VROShaderProgram> _boundShader;

};

#endif
#endif /* VRORenderContextMetal_h */
