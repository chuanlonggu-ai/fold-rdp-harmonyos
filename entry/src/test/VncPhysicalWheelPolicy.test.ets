import { describe, it, expect } from '@ohos/hypium';
import {
  accumulateVncPhysicalTouchpadWheel,
  resetVncPhysicalWheelState,
  resolveVncPhysicalWheelRoute,
  shouldTreatPhysicalAxisAsContinuous,
  VNC_PHYSICAL_TOUCHPAD_MAX_DELTA,
  VncPhysicalWheelState,
  vncPhysicalMouseWheelDelta
} from '../main/ets/services/VncPhysicalWheelPolicy';

function accumulateTwoSamples(rawDelta: number): number {
  let state: VncPhysicalWheelState = resetVncPhysicalWheelState();
  let totalClicks: number = 0;
  for (let index: number = 0; index < 2; index++) {
    const sample = accumulateVncPhysicalTouchpadWheel(rawDelta, state, 1);
    totalClicks += sample.clicks;
    state = sample.state;
  }
  return totalClicks;
}

export default function vncPhysicalWheelPolicyTest(): void {
  describe('VncPhysicalWheelPolicy', (): void => {
    it('uses_mouse_only_scroll_step_before_axis_lifecycle_metadata', 0, (): void => {
      expect(shouldTreatPhysicalAxisAsContinuous(true, 0, 45, 0)).assertFalse();
      expect(shouldTreatPhysicalAxisAsContinuous(false, 2, 45, 0)).assertFalse();
      expect(shouldTreatPhysicalAxisAsContinuous(false, 2, 120, 16)).assertFalse();
      expect(shouldTreatPhysicalAxisAsContinuous(false, 0, 1, 100)).assertFalse();
    });

    it('keeps_ambiguous_mouse_none_events_discrete_without_scroll_step', 0, (): void => {
      expect(shouldTreatPhysicalAxisAsContinuous(false, 0, undefined, 0)).assertFalse();
      expect(shouldTreatPhysicalAxisAsContinuous(false, 0, undefined, 20)).assertFalse();
      expect(vncPhysicalMouseWheelDelta(1)).assertEqual(1);
      expect(vncPhysicalMouseWheelDelta(-1)).assertEqual(-1);
    });

    it('recognizes_touchpad_and_explicit_axis_lifecycle_as_continuous', 0, (): void => {
      expect(shouldTreatPhysicalAxisAsContinuous(false, 2, undefined, 16)).assertTrue();
      expect(shouldTreatPhysicalAxisAsContinuous(true, 2, undefined, 100)).assertTrue();
      expect(shouldTreatPhysicalAxisAsContinuous(true, 0, undefined, 100)).assertTrue();
    });

    it('resolves_begin_end_cancel_lifecycle_without_forwarding_cancel', 0, (): void => {
      const begin = resolveVncPhysicalWheelRoute(false, 1, undefined);
      expect(begin.continuous).assertTrue();
      expect(begin.resetBefore).assertTrue();
      expect(begin.resetAfter).assertFalse();

      const end = resolveVncPhysicalWheelRoute(false, 3, undefined);
      expect(end.continuous).assertTrue();
      expect(end.resetAfter).assertTrue();
      expect(end.cancel).assertFalse();

      const cancel = resolveVncPhysicalWheelRoute(false, 4, undefined);
      expect(cancel.continuous).assertTrue();
      expect(cancel.resetAfter).assertTrue();
      expect(cancel.cancel).assertTrue();

      const mouse = resolveVncPhysicalWheelRoute(false, 2, 1);
      expect(mouse.continuous).assertFalse();
      expect(mouse.resetBefore).assertFalse();
      expect(mouse.resetAfter).assertFalse();
    });

    it('maps_each_mouse_notch_to_one_tick_whatever_the_local_scroll_step', 0, (): void => {
      expect(vncPhysicalMouseWheelDelta(45, 3)).assertEqual(1);
      expect(vncPhysicalMouseWheelDelta(-45, 3)).assertEqual(-1);
      expect(vncPhysicalMouseWheelDelta(120, 1)).assertEqual(1);
      expect(vncPhysicalMouseWheelDelta(1, undefined)).assertEqual(1);
      expect(vncPhysicalMouseWheelDelta(-1, Number.NaN)).assertEqual(-1);
      expect(vncPhysicalMouseWheelDelta(120, 100)).assertEqual(1);
    });

    it('sends_fine_motion_on_each_sample_at_the_same_total_distance', 0, (): void => {
      for (const raw of [1, 45, 120, -45]) {
        const sign = raw > 0 ? 1 : -1;
        const first = accumulateVncPhysicalTouchpadWheel(raw, resetVncPhysicalWheelState(), 1);
        expect(first.clicks).assertEqual(sign);
        expect(accumulateTwoSamples(raw)).assertEqual(3 * sign);
      }
    });

    it('scales_fractional_motion_before_converting_to_wire_clicks', 0, (): void => {
      let state = resetVncPhysicalWheelState();
      const expected = [0, 1, 1, 1];
      for (const clicks of expected) {
        const step = accumulateVncPhysicalTouchpadWheel(45, state, 1, 0, -1, 50);
        expect(step.clicks).assertEqual(clicks);
        state = step.state;
      }
    });

    it('rebases_large_first_samples_before_fine_motion_can_starve', 0, (): void => {
      let state: VncPhysicalWheelState = resetVncPhysicalWheelState();
      const large = accumulateVncPhysicalTouchpadWheel(120, state, 1);
      state = large.state;
      const fineOne = accumulateVncPhysicalTouchpadWheel(1, state, 1);
      expect(fineOne.clicks).assertEqual(2);
      expect(fineOne.state.axisUnit).assertEqual(1);

      const medium = accumulateVncPhysicalTouchpadWheel(45,
        resetVncPhysicalWheelState(), 1);
      const mediumFine = accumulateVncPhysicalTouchpadWheel(1, medium.state, 1);
      expect(mediumFine.clicks).assertEqual(2);
      expect(mediumFine.state.pendingUnits).assertEqual(0);

      const small = accumulateVncPhysicalTouchpadWheel(1,
        resetVncPhysicalWheelState(), 1);
      const accelerated = accumulateVncPhysicalTouchpadWheel(45, small.state, 1);
      expect(accelerated.clicks).assertEqual(6);
      expect(accelerated.state.pendingUnits).assertEqual(20);
    });

    it('clears_stale_fraction_on_direction_change_and_caps_fast_samples', 0, (): void => {
      let state: VncPhysicalWheelState = resetVncPhysicalWheelState();
      const first = accumulateVncPhysicalTouchpadWheel(45, state, 1);
      state = first.state;
      const second = accumulateVncPhysicalTouchpadWheel(45, state, 1);
      state = second.state;
      expect(second.clicks).assertEqual(2);
      expect(second.state.pendingUnits).assertEqual(0);

      const reversed = accumulateVncPhysicalTouchpadWheel(-45, state, 1);
      expect(reversed.clicks).assertEqual(-1);
      expect(reversed.state.pendingUnits).assertEqual(-20);

      const fast = accumulateVncPhysicalTouchpadWheel(1000,
        resetVncPhysicalWheelState(), 10);
      expect(fast.clicks).assertEqual(VNC_PHYSICAL_TOUCHPAD_MAX_DELTA * 3);
      expect(fast.state.pendingUnits).assertEqual(0);
    });

    it('does_not_leak_fraction_across_idle_gaps_or_input_sources', 0, (): void => {
      let state: VncPhysicalWheelState = resetVncPhysicalWheelState();
      const first = accumulateVncPhysicalTouchpadWheel(45, state, 1, 100, 1);
      expect(first.state.pendingUnits).assertEqual(20);
      const afterIdle = accumulateVncPhysicalTouchpadWheel(45, first.state, 1, 400, 1);
      expect(afterIdle.clicks).assertEqual(1);
      expect(afterIdle.state.pendingUnits).assertEqual(20);

      const afterSourceChange = accumulateVncPhysicalTouchpadWheel(
        45, first.state, 1, 120, 2);
      expect(afterSourceChange.clicks).assertEqual(1);
      expect(afterSourceChange.state.pendingUnits).assertEqual(20);
    });
  });
}
