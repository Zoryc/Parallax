package com.lvonasek.arcore3dscanner.ml;

import android.app.AlertDialog;
import android.preference.Preference;
import android.preference.PreferenceActivity;
import android.preference.SwitchPreference;

import com.lvonasek.arcore3dscanner.R;

import java.io.File;
import java.util.Locale;

/** The "AI depth" block of the settings (res/xml/settings.xml, post-processing screen). */
public final class AiDepthSettings {

  private AiDepthSettings() {}

  public static void bind(PreferenceActivity activity) {
    SwitchPreference toggle = (SwitchPreference) activity.findPreference(activity.getString(R.string.pref_ai_depth));
    Preference model = activity.findPreference(activity.getString(R.string.pref_ai_model));
    if (toggle == null || model == null)
      return;
    updateModelSummary(activity, model);
    toggle.setOnPreferenceChangeListener((preference, newValue) -> {
      if (!(Boolean) newValue || AiDepth.isModelAvailable(activity))
        return true;
      // turning it on without a model: offer the download; it stays off until the model is there
      ModelDownloader.offer(activity, ok -> {
        if (ok && AiDepth.isModelAvailable(activity)) {
          toggle.setChecked(true);
        }
        updateModelSummary(activity, model);
      });
      return false;
    });
    model.setOnPreferenceClickListener(preference -> {
      File downloaded = AiDepth.getDownloadedFile(activity, ModelInfo.DEFAULT);
      if (!downloaded.exists()) {
        if (AiDepth.isModelAvailable(activity))
          ModelDownloader.showManual(activity, activity.getString(R.string.ai_depth_model_manual_present));
        else
          ModelDownloader.offer(activity, ok -> updateModelSummary(activity, model));
        return true;
      }
      new AlertDialog.Builder(activity)
              .setTitle(R.string.ai_depth_model)
              .setMessage(R.string.ai_depth_delete_question)
              .setPositiveButton(R.string.ai_depth_delete, (d, w) -> {
                ModelDownloader.delete(activity);
                if (!AiDepth.isModelAvailable(activity)) {
                  AiDepth.setEnabled(activity, false);
                  toggle.setChecked(false);
                }
                updateModelSummary(activity, model);
              })
              .setNegativeButton(android.R.string.cancel, null)
              .show();
      return true;
    });
  }

  private static void updateModelSummary(PreferenceActivity activity, Preference pref) {
    ModelInfo info = ModelInfo.DEFAULT;
    File file = AiDepth.findModel(activity, info);
    if (file == null) {
      pref.setSummary(activity.getString(R.string.ai_depth_model_missing));
    } else {
      boolean manual = !file.equals(AiDepth.getDownloadedFile(activity, info));
      pref.setSummary(String.format(Locale.US, "%s %s, %.0f MB%s", info.name, info.version, file.length() / 1e6,
              manual ? " (" + activity.getString(R.string.ai_depth_model_manual) + ")" : ""));
    }
  }
}
