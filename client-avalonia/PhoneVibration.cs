// PhoneVibration — the console's rumble, felt on the phone during Remote Play.

#if ANDROID
using System;
using Android.Content;
using Android.OS;

namespace PS5Suite
{
    internal sealed class PhoneVibration
    {
        private readonly Vibrator? _vibrator;
        private readonly object _gate = new();
        private int _level;
        private long _startedMs;

        public PhoneVibration()
        {
            var context = global::Android.App.Application.Context;
            if (OperatingSystem.IsAndroidVersionAtLeast(31))
                _vibrator = (context.GetSystemService(Context.VibratorManagerService) as VibratorManager)?.DefaultVibrator;
            else
                _vibrator = context.GetSystemService(Context.VibratorService) as Vibrator;
        }

        // 0 = stop, 255 = strongest. Called from the stream's threads, often.
        public void Set(int level)
        {
            if (_vibrator == null || !_vibrator.HasVibrator) return;
            lock (_gate)
            {
                long now = System.Environment.TickCount64;
                if (level == 0)
                {
                    if (_level != 0) _vibrator.Cancel();
                    _level = 0;
                    return;
                }
                // restarting for every small change would only make it stutter
                if (_level != 0 && Math.Abs(level - _level) < 24 && now - _startedMs < 1500) return;
                _level = level;
                _startedMs = now;
                if (OperatingSystem.IsAndroidVersionAtLeast(26))
                    _vibrator.Vibrate(VibrationEffect.CreateOneShot(2000, level));
                else
                {
#pragma warning disable CA1422 // the only call before Android 8
                    _vibrator.Vibrate(2000);
#pragma warning restore CA1422
                }
            }
        }
    }
}
#endif
