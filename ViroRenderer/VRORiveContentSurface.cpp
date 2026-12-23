//
//  VRORiveContentSurface.cpp
//  ViroRenderer
//
//  The parts of VRORiveContent that touch scene objects: setting a material up
//  to show the texture, and mapping a hit on a VROSurface back to it.
//

#include "VRORiveContent.h"

#include "VROHitTestResult.h"
#include "VROMaterial.h"
#include "VROMatrix4f.h"
#include "VRONode.h"
#include "VROSurface.h"
#include "VROTexture.h"
#include "VROVector3f.h"

#include <cmath>

void VRORiveContent::applyTo(const std::shared_ptr<VROMaterial> &material) const {
    material->getDiffuse().setColor({ 1.0, 1.0, 1.0, 1.0 });
    material->getDiffuse().setTexture(getTexture());
    material->setLightingModel(VROLightingModel::Constant);
    material->setBlendMode(VROBlendMode::PremultiplyAlpha);
    material->setNeedsToneMapping(false);
}

bool VRORiveContent::getPointerPosition(const VROVector3f &worldLocation,
                                        const VROMatrix4f &surfaceTransform,
                                        const VROSurface &surface,
                                        float *outXPx, float *outYPx) const {
    const float width = surface.getWidth();
    const float height = surface.getHeight();
    if (!(width > 0.0f) || !(height > 0.0f)) {
        return false;
    }
    // VROSurface puts (u0, v0) at its top left and (u1, v1) at its bottom right,
    // around its x, y centre. Row 0 of the texture is the top of the artboard.
    const VROVector3f local = surfaceTransform.invert().multiply(worldLocation);
    const float s = (local.x - surface.getX()) / width + 0.5f;
    const float t = 0.5f - (local.y - surface.getY()) / height;
    const float x = (surface.getU0() + s * (surface.getU1() - surface.getU0())) * getWidth();
    const float y = (surface.getV0() + t * (surface.getV1() - surface.getV0())) * getHeight();
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    *outXPx = x;
    *outYPx = y;
    return true;
}

bool VRORiveContent::getPointerPosition(const VROHitTestResult &hit,
                                        float *outXPx, float *outYPx) const {
    const std::shared_ptr<VRONode> node = hit.getNode();
    if (!node) {
        return false;
    }
    const std::shared_ptr<VROSurface> surface =
        std::dynamic_pointer_cast<VROSurface>(node->getGeometry());
    if (!surface) {
        return false;
    }
    return getPointerPosition(hit.getLocation(), node->getWorldTransform(), *surface,
                              outXPx, outYPx);
}
