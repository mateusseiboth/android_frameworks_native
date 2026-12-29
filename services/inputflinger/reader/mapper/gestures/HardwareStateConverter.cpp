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

// clang-format off
#include "../Macros.h"
// clang-format on
#include "gestures/HardwareStateConverter.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <vector>

#include <com_android_input_flags.h>
#include <linux/input-event-codes.h>

namespace android {

HardwareStateConverter::HardwareStateConverter(const InputDeviceContext& deviceContext,
                                               MultiTouchMotionAccumulator& motionAccumulator)
      : mDeviceContext(deviceContext),
        mMotionAccumulator(motionAccumulator),
        mTouchButtonAccumulator(deviceContext),
        mIsSemiMt(deviceContext.hasInputProperty(INPUT_PROP_SEMI_MT)) {
    mTouchButtonAccumulator.configure();
}

std::optional<SelfContainedHardwareState> HardwareStateConverter::processRawEvent(
        const RawEvent& rawEvent) {
    std::optional<SelfContainedHardwareState> out;
    if (rawEvent.type == EV_SYN && rawEvent.code == SYN_REPORT) {
        out = produceHardwareState(rawEvent.when);
        mMotionAccumulator.finishSync();
        mHasMscTimestampInFrame = false;
    }
    if (rawEvent.type == EV_MSC && rawEvent.code == MSC_TIMESTAMP) {
        mMscTimestamp = rawEvent.value;
        mHasMscTimestampInFrame = true;
    }
    mCursorButtonAccumulator.process(rawEvent);
    mMotionAccumulator.process(rawEvent);
    mTouchButtonAccumulator.process(rawEvent);
    return out;
}

SelfContainedHardwareState HardwareStateConverter::produceHardwareState(nsecs_t when) {
    SelfContainedHardwareState schs;
    // The gestures library uses doubles to represent timestamps in seconds.
    schs.state.timestamp = std::chrono::duration<stime_t>(std::chrono::nanoseconds(when)).count();
    schs.state.msc_timestamp =
            std::chrono::duration<stime_t>(std::chrono::microseconds(resolveMscTimestamp(when)))
                    .count();

    schs.state.buttons_down = 0;
    if (mCursorButtonAccumulator.isLeftPressed()) {
        schs.state.buttons_down |= GESTURES_BUTTON_LEFT;
    }
    if (mCursorButtonAccumulator.isMiddlePressed()) {
        schs.state.buttons_down |= GESTURES_BUTTON_MIDDLE;
    }
    if (mCursorButtonAccumulator.isRightPressed()) {
        schs.state.buttons_down |= GESTURES_BUTTON_RIGHT;
    }
    if (mCursorButtonAccumulator.isBackPressed() || mCursorButtonAccumulator.isSidePressed()) {
        schs.state.buttons_down |= GESTURES_BUTTON_BACK;
    }
    if (mCursorButtonAccumulator.isForwardPressed() || mCursorButtonAccumulator.isExtraPressed()) {
        schs.state.buttons_down |= GESTURES_BUTTON_FORWARD;
    }

    schs.fingers.clear();
    for (size_t i = 0; i < mMotionAccumulator.getSlotCount(); i++) {
        MultiTouchMotionAccumulator::Slot slot = mMotionAccumulator.getSlot(i);
        if (!slot.isInUse()) {
            continue;
        }

        FingerState& fingerState = schs.fingers.emplace_back();
        fingerState = {};
        fingerState.touch_major = slot.getTouchMajor();
        fingerState.touch_minor = slot.getTouchMinor();
        fingerState.width_major = slot.getToolMajor();
        fingerState.width_minor = slot.getToolMinor();
        fingerState.pressure = slot.getPressure();
        fingerState.orientation = slot.getOrientation();
        fingerState.position_x = slot.getX();
        fingerState.position_y = slot.getY();
        fingerState.tracking_id = slot.getTrackingId();
        fingerState.tool_type = slot.getToolType() == ToolType::PALM
                ? FingerState::ToolType::kPalm
                : FingerState::ToolType::kFinger;
    }
    if (mIsSemiMt) {
        moveWithFirstContact(schs.fingers);
    }
    schs.state.fingers = schs.fingers.data();
    schs.state.finger_cnt = schs.fingers.size();
    schs.state.touch_cnt = mTouchButtonAccumulator.getTouchCount();
    return schs;
}

// The gestures library reads an msc_timestamp of 0 as "the device clock restarted": it re-bases
// its clock on that frame, and the next real MSC_TIMESTAMP is then added to the system time,
// pushing the touchpad clock seconds into the future until the next 0 pulls it back. hid-multitouch
// sends some frames without MSC_TIMESTAMP (the lift-off of a contact it reported as a palm, the
// sticky-finger release), so a touchpad that does report MSC_TIMESTAMP must not get 0 for them.
// Such a frame gets the last device timestamp moved forward by the system time elapsed since.
int64_t HardwareStateConverter::resolveMscTimestamp(nsecs_t when) {
    if (mHasMscTimestampInFrame) {
        mLastMscTimestamp = mMscTimestamp;
        mLastMscTimestampWhen = when;
        mHasMscTimestampReference = true;
        return mMscTimestamp;
    }
    if (!mHasMscTimestampReference) {
        return 0;
    }
    const nsecs_t elapsed = std::max<nsecs_t>(0, when - mLastMscTimestampWhen);
    return mLastMscTimestamp +
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::nanoseconds(elapsed))
                    .count();
}

// A semi-MT touchpad (INPUT_PROP_SEMI_MT: ALPS v3-v5, older Synaptics and Elantech) tracks one
// contact; the other slots are corners of the bounding box of all fingers, taken from a coarse
// sensor bitmap. Such a corner stands still while the finger moves and then jumps by a bitmap step
// (4 mm on an ALPS v3), so the gestures library sees one finger resting and one moving and reads a
// two finger scroll as pointer motion, with jumps. As libinput does for these pads, the other
// contacts move with the first one: each keeps the offset from the first contact that it had in
// the frame it appeared, so the fingers stay as far apart as they landed and move together.
void HardwareStateConverter::moveWithFirstContact(std::vector<FingerState>& fingers) {
    if (fingers.empty()) {
        mSemiMtOffsets.clear();
        return;
    }
    const FingerState& first = fingers.front();
    if (first.tracking_id != mSemiMtFirstTrackingId) {
        mSemiMtFirstTrackingId = first.tracking_id;
        mSemiMtOffsets.clear();
    }
    std::map<short, SemiMtOffset> offsets;
    for (auto finger = fingers.begin() + 1; finger != fingers.end(); ++finger) {
        const SemiMtOffset landed{finger->position_x - first.position_x,
                                  finger->position_y - first.position_y};
        const auto entry = mSemiMtOffsets.try_emplace(finger->tracking_id, landed).first;
        finger->position_x = first.position_x + entry->second.x;
        finger->position_y = first.position_y + entry->second.y;
        offsets.insert(*entry);
    }
    mSemiMtOffsets = std::move(offsets);
}

void HardwareStateConverter::reset() {
    mCursorButtonAccumulator.reset(mDeviceContext);
    mTouchButtonAccumulator.reset();
    mMscTimestamp = 0;
    mHasMscTimestampInFrame = false;
    mHasMscTimestampReference = false;
    mLastMscTimestamp = 0;
    mLastMscTimestampWhen = 0;
    mSemiMtFirstTrackingId = -1;
    mSemiMtOffsets.clear();
}

} // namespace android
