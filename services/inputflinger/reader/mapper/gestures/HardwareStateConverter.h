/*
 * Copyright 2022 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <map>
#include <optional>
#include <set>
#include <vector>

#include <utils/Timers.h>

#include "EventHub.h"
#include "InputDevice.h"
#include "accumulator/CursorButtonAccumulator.h"
#include "accumulator/MultiTouchMotionAccumulator.h"
#include "accumulator/TouchButtonAccumulator.h"
#include "include/TouchpadHardwareState.h"

#include "TouchpadHardwareState.h"
#include "include/gestures.h"

namespace android {

// Converts RawEvents into the HardwareState structs used by the gestures library.
class HardwareStateConverter {
public:
    HardwareStateConverter(const InputDeviceContext& deviceContext,
                           MultiTouchMotionAccumulator& motionAccumulator);

    std::optional<SelfContainedHardwareState> processRawEvent(const RawEvent& event);
    void reset();

private:
    SelfContainedHardwareState produceHardwareState(nsecs_t when);
    int64_t resolveMscTimestamp(nsecs_t when);
    void moveWithFirstContact(std::vector<FingerState>& fingers);

    const InputDeviceContext& mDeviceContext;
    CursorButtonAccumulator mCursorButtonAccumulator;
    MultiTouchMotionAccumulator& mMotionAccumulator;
    TouchButtonAccumulator mTouchButtonAccumulator;
    int32_t mMscTimestamp = 0;
    bool mHasMscTimestampInFrame = false;
    // The last frame that carried MSC_TIMESTAMP, for the frames hid-multitouch sends without it.
    bool mHasMscTimestampReference = false;
    int64_t mLastMscTimestamp = 0;
    nsecs_t mLastMscTimestampWhen = 0;
    // Semi-MT pads: the contacts after the first one follow it at a fixed offset.
    struct SemiMtOffset {
        float x;
        float y;
    };
    const bool mIsSemiMt;
    short mSemiMtFirstTrackingId = -1;
    std::map<short, SemiMtOffset> mSemiMtOffsets;
};

} // namespace android
