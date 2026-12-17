/*
 * Copyright (c) 2021 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef HDI_DRM_COMPOSITION_H
#define HDI_DRM_COMPOSITION_H
#include <deque>
#include <set>
#include <vector>
#include <memory>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "drm_device.h"
#include "hdi_composer.h"
#include "hdi_device_common.h"
#include "hdi_drm_layer.h"

namespace OHOS {
namespace HDI {
namespace DISPLAY {
class AtomicReqPtr {
public:
    explicit AtomicReqPtr(drmModeAtomicReqPtr ptr) : mPtr(ptr) {}
    virtual ~AtomicReqPtr()
    {
        if (mPtr != nullptr)
            drmModeAtomicFree(mPtr);
    }
    drmModeAtomicReqPtr Get() const
    {
        return mPtr;
    }

private:
    drmModeAtomicReqPtr mPtr;
};

class HdiDrmComposition : public HdiComposition {
public:
    HdiDrmComposition(const std::shared_ptr<DrmConnector> &connector,
                                      const std::shared_ptr<DrmCrtc> &crtc,
                                      const std::shared_ptr<DrmDevice> &drmDevice);
    ~HdiDrmComposition() override;
    int32_t Init() override;
    int32_t SetLayers(std::vector<HdiLayer *> &layers, HdiLayer &clientLayer) override;
    int32_t Apply(bool modeSet) override;
    int32_t UpdateMode(std::unique_ptr<DrmModeBlock> &modeBlock);

private:
    // oneir: hwc — геометрия слоя: область на экране (CRTC) и область источника (SRC, в пикселях)
    struct PlaneRect {
        int32_t x = 0;
        int32_t y = 0;
        int32_t w = 0;
        int32_t h = 0;
    };
    // слой и выбранная для него плоскость (клиентский слой — на основной)
    struct PlaneAssignment {
        HdiLayer *layer = nullptr;
        std::shared_ptr<DrmPlane> plane;
        bool isClient = false;
        uint32_t zposOrder = 0;
        bool opaque = false;   // вывести как непрозрачный (формат без альфы) — нижний слой на основной плоскости
    };
    int32_t ApplyPlane(HdiDrmLayer &layer, HdiLayer &hlayer, DrmPlane &drmPlane, drmModeAtomicReqPtr pset);
    int32_t ApplyPlane(const PlaneAssignment &as, drmModeAtomicReqPtr pset, bool withFence);
    int32_t SetSrcProperty(DrmPlane &drmPlane, drmModeAtomicReqPtr pset, int32_t bufferW, int32_t bufferH);
    int32_t SetCrtcProperty(DrmPlane &drmPlane, drmModeAtomicReqPtr pset, int32_t bufferW, int32_t bufferH);
    int32_t SetPlaneRects(DrmPlane &drmPlane, drmModeAtomicReqPtr pset, const PlaneRect &crtc, const PlaneRect &src);
    int32_t RemoveUnusePlane(drmModeAtomicReqPtr pset);
    int32_t FindPlaneAndApply(drmModeAtomicReqPtr pset);
    bool CanScanout(HdiLayer &layer, const DrmPlane &plane) const;
    bool IsFullScreen(HdiLayer &layer) const;
    bool TestAssignment(const std::vector<PlaneAssignment> &assignment);
    // oneir: FB на экране. Выведенный кадр держит FB всех своих плоскостей, пока не выведен следующий
    // кадр (сигнал его OUT_FENCE): до этого FB может сканироваться, и drmModeRmFB отключил бы плоскость.
    struct ScanoutFrame {
        std::vector<std::shared_ptr<DrmGemBuffer>> fbs;
        int outFence = -1;   // OUT_FENCE коммита кадра: сигнал - кадр на экране
    };
    void RetireScanout();
    std::vector<std::shared_ptr<DrmGemBuffer>> mPendingFbs;  // FB готовящегося коммита (заполняет ApplyPlane)
    std::deque<ScanoutFrame> mScanout;                         // выведенные кадры, последний - на экране
    std::vector<PlaneAssignment> mAssignment;   // раскладка текущего кадра
    std::vector<HdiLayer *> mFrameLayers;       // все слои кадра (для release fence)
    std::shared_ptr<DrmDevice> mDrmDevice;
    std::shared_ptr<DrmConnector> mConnector;
    std::shared_ptr<DrmCrtc> mCrtc;
    std::vector<std::shared_ptr<DrmPlane>> mPrimPlanes;
    std::vector<std::shared_ptr<DrmPlane>> mOverlayPlanes;
    std::vector<std::shared_ptr<DrmPlane>> mPlanes;
    std::set<uint32_t> mEnabledPlanes;  // oneir: busyfix — плоскости, включённые composer'ом (их и выключать)
};
} // OHOS
} // HDI
} // DISPLAY

#endif // HDI_DRM_COMPOSITION_H
