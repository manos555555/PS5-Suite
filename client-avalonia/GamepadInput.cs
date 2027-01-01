// GamepadInput — a controller plugged into the PC, for Remote Play.
//
// Uses only what Windows already ships: XInput for Xbox-type pads and the
// winmm joystick calls for Sony pads (DualSense, DualShock 4), which XInput
// does not see. On Sony pads L2/R2 are read as buttons, so they are all or
// nothing.

using System;
using System.Runtime.InteropServices;
using static PS5Suite.ChiakiNative;

namespace PS5Suite
{
    internal readonly record struct PadState(uint Buttons, short Lx, short Ly, short Rx, short Ry, byte L2, byte R2)
    {
        public static readonly PadState Idle = default;

        // two sources at once (keyboard and pad): either may press a button,
        // and the stick pushed further wins
        public PadState Or(PadState o) => new(
            Buttons | o.Buttons,
            Further(Lx, o.Lx), Further(Ly, o.Ly), Further(Rx, o.Rx), Further(Ry, o.Ry),
            Math.Max(L2, o.L2), Math.Max(R2, o.R2));

        private static short Further(short a, short b) => Math.Abs((int)a) >= Math.Abs((int)b) ? a : b;
    }

    internal sealed class GamepadInput
    {
        // ignore the small drift of a resting stick
        private const int DeadZone = 4000;

        private int _xinput = -1;
        private int _joystick = -1;
        private long _nextScanMs;

        [StructLayout(LayoutKind.Sequential)]
        private struct MacPad
        {
            public uint Buttons;
            public short Lx, Ly, Rx, Ry;
            public byte L2, R2;
        }

        [DllImport("SuiteMac")] private static extern int sm_read(out MacPad pad);
        private bool _macConnected;
        public string Name => _macConnected ? "Game Controller" : _xinput >= 0 ? "Xbox controller" : _joystick >= 0 ? "PlayStation controller" : "";

        public PadState Read()
        {
            if (OperatingSystem.IsMacOS())
            {
                _macConnected = sm_read(out var pad) != 0;
                if (!_macConnected) return PadState.Idle;
                if (pad.L2 > 30) pad.Buttons |= BTN_L2; else pad.L2 = 0;
                if (pad.R2 > 30) pad.Buttons |= BTN_R2; else pad.R2 = 0;
                return new PadState(pad.Buttons, Axis(pad.Lx), Axis(pad.Ly),
                    Axis(pad.Rx), Axis(pad.Ry), pad.L2, pad.R2);
            }
            if (!OperatingSystem.IsWindows()) return PadState.Idle;
            try
            {
                // asking an empty slot is slow, so look for pads only now and then
                if (_xinput < 0 && _joystick < 0)
                {
                    long now = Environment.TickCount64;
                    if (now < _nextScanMs) return PadState.Idle;
                    _nextScanMs = now + 2000;
                    Scan();
                }
                if (_xinput >= 0)
                {
                    if (XInputGetState((uint)_xinput, out var x) == 0) return FromXInput(x.Pad);
                    _xinput = -1;
                }
                if (_joystick >= 0)
                {
                    var info = new JoyInfoEx { Size = (uint)Marshal.SizeOf<JoyInfoEx>(), Flags = JoyReturnAll };
                    if (joyGetPosEx((uint)_joystick, ref info) == 0) return FromSony(info);
                    _joystick = -1;
                }
            }
            catch (DllNotFoundException) { _nextScanMs = long.MaxValue; }
            catch (EntryPointNotFoundException) { _nextScanMs = long.MaxValue; }
            return PadState.Idle;
        }

        // Xbox-type pads only: winmm cannot drive the motors of a Sony pad.
        public void Vibrate(byte low, byte high)
        {
            if (_xinput < 0 || !OperatingSystem.IsWindows()) return;
            var v = new XInputVibration { Low = (ushort)(low * 257), High = (ushort)(high * 257) };
            XInputSetState((uint)_xinput, ref v);
        }

        private void Scan()
        {
            for (uint i = 0; i < 4; i++)
                if (XInputGetState(i, out _) == 0) { _xinput = (int)i; return; }

            var caps = new byte[728];   // JOYCAPSW; the maker id comes first
            uint count = Math.Min(joyGetNumDevs(), 16u);
            for (uint i = 0; i < count; i++)
            {
                if (joyGetDevCaps((UIntPtr)i, caps, (uint)caps.Length) != 0) continue;
                if (BitConverter.ToUInt16(caps, 0) != 0x054C) continue;   // Sony
                var info = new JoyInfoEx { Size = (uint)Marshal.SizeOf<JoyInfoEx>(), Flags = JoyReturnAll };
                if (joyGetPosEx(i, ref info) == 0) { _joystick = (int)i; return; }
            }
        }

        private static short Axis(int v) => Math.Abs(v) < DeadZone ? (short)0 : (short)Math.Clamp(v, -32768, 32767);

        private static PadState FromXInput(XInputPad p)
        {
            uint b = 0;
            void Map(int bit, uint button) { if ((p.Buttons & bit) != 0) b |= button; }
            Map(0x0001, BTN_DPAD_UP); Map(0x0002, BTN_DPAD_DOWN);
            Map(0x0004, BTN_DPAD_LEFT); Map(0x0008, BTN_DPAD_RIGHT);
            Map(0x0010, BTN_OPTIONS); Map(0x0020, BTN_SHARE);
            Map(0x0040, BTN_L3); Map(0x0080, BTN_R3);
            Map(0x0100, BTN_L1); Map(0x0200, BTN_R1);
            Map(0x1000, BTN_CROSS); Map(0x2000, BTN_MOON);
            Map(0x4000, BTN_BOX); Map(0x8000, BTN_PYRAMID);
            byte l2 = p.LeftTrigger > 30 ? p.LeftTrigger : (byte)0;
            byte r2 = p.RightTrigger > 30 ? p.RightTrigger : (byte)0;
            if (l2 > 0) b |= BTN_L2;
            if (r2 > 0) b |= BTN_R2;
            // XInput counts up as positive, the console counts down as positive
            return new PadState(b, Axis(p.Lx), Axis(-p.Ly), Axis(p.Rx), Axis(-p.Ry), l2, r2);
        }

        private static PadState FromSony(JoyInfoEx j)
        {
            uint b = 0;
            // button order of DualSense and DualShock 4 as Windows numbers them
            ReadOnlySpan<uint> map = stackalloc uint[]
            {
                BTN_BOX, BTN_CROSS, BTN_MOON, BTN_PYRAMID, BTN_L1, BTN_R1, BTN_L2, BTN_R2,
                BTN_SHARE, BTN_OPTIONS, BTN_L3, BTN_R3, BTN_PS, BTN_TOUCHPAD
            };
            for (int i = 0; i < map.Length; i++)
                if ((j.Buttons & (1u << i)) != 0) b |= map[i];

            if (j.Pov <= 35999)   // hundredths of a degree, clockwise from up
            {
                if (j.Pov >= 31500 || j.Pov <= 4500) b |= BTN_DPAD_UP;
                if (j.Pov >= 4500 && j.Pov <= 13500) b |= BTN_DPAD_RIGHT;
                if (j.Pov >= 13500 && j.Pov <= 22500) b |= BTN_DPAD_DOWN;
                if (j.Pov >= 22500 && j.Pov <= 31500) b |= BTN_DPAD_LEFT;
            }

            return new PadState(b,
                Axis((int)j.X - 32768), Axis((int)j.Y - 32768),
                Axis((int)j.Z - 32768), Axis((int)j.R - 32768),
                (b & BTN_L2) != 0 ? (byte)255 : (byte)0,
                (b & BTN_R2) != 0 ? (byte)255 : (byte)0);
        }

        // ---------------- Windows ----------------

        [StructLayout(LayoutKind.Sequential)]
        private struct XInputPad
        {
            public ushort Buttons;
            public byte LeftTrigger, RightTrigger;
            public short Lx, Ly, Rx, Ry;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct XInputState
        {
            public uint Packet;
            public XInputPad Pad;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct XInputVibration
        {
            public ushort Low, High;
        }

        private const uint JoyReturnAll = 0xFF;

        [StructLayout(LayoutKind.Sequential)]
        private struct JoyInfoEx
        {
            public uint Size, Flags, X, Y, Z, R, U, V, Buttons, ButtonNumber, Pov, Reserved1, Reserved2;
        }

        [DllImport("xinput1_4.dll")]
        private static extern uint XInputGetState(uint userIndex, out XInputState state);
        [DllImport("xinput1_4.dll")]
        private static extern uint XInputSetState(uint userIndex, ref XInputVibration vibration);
        [DllImport("winmm.dll")]
        private static extern uint joyGetNumDevs();
        [DllImport("winmm.dll", EntryPoint = "joyGetDevCapsW")]
        private static extern uint joyGetDevCaps(UIntPtr id, [Out] byte[] caps, uint size);
        [DllImport("winmm.dll")]
        private static extern uint joyGetPosEx(uint id, ref JoyInfoEx info);
    }
}
