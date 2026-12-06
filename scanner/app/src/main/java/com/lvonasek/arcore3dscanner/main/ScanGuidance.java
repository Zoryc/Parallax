package com.lvonasek.arcore3dscanner.main;

import android.content.res.Resources;

import com.lvonasek.arcore3dscanner.R;

/**
 * On-screen scanning hint ("move slowly and sideways").
 *
 * The native side (common/arcore/arcore.cc, ARCore::UpdateGuidance) decides from ARCore's
 * tracking state and failure reason, the camera's angular and linear speed, and how much
 * fresh, confident raw depth arrives. Camera-only depth needs sideways motion (parallax),
 * so every hint ends with "move slowly and sideways".
 */
public final class ScanGuidance {

  // Must match oc::ScanHint in common/arcore/arcore.h
  static final int HINT_NONE = 0;
  static final int HINT_TOO_FAST = 1;
  static final int HINT_TURNING = 2;
  static final int HINT_FEW_FEATURES = 3;
  static final int HINT_DARK = 4;
  static final int HINT_LITTLE_DEPTH = 5;

  private ScanGuidance() {}

  private static native int nativeGetHint();

  /** Current hint text, or "" when there is nothing to say. */
  static String getHint(Resources r) {
    int hint;
    try {
      hint = nativeGetHint();
    } catch (UnsatisfiedLinkError e) {
      return "";
    }
    String reason;
    switch (hint) {
      case HINT_TOO_FAST:
        reason = r.getString(R.string.hint_too_fast);
        break;
      case HINT_TURNING:
        reason = r.getString(R.string.hint_turning);
        break;
      case HINT_FEW_FEATURES:
        reason = r.getString(R.string.hint_few_features);
        break;
      case HINT_DARK:
        reason = r.getString(R.string.hint_dark);
        break;
      case HINT_LITTLE_DEPTH:
        reason = r.getString(R.string.hint_little_depth);
        break;
      default:
        return "";
    }
    return reason + "\n" + r.getString(R.string.hint_move_sideways);
  }
}
