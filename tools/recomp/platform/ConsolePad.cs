// Feeds the console's controller into Unity's Input System as an ordinary Gamepad.
// PEAK ships the Input System built for Windows, which has no Android controller support, so the
// loader hands over the pad state directly. Without the loader (Android emulator) nothing happens.
using System;
using System.Runtime.InteropServices;
using UnityEngine;
using UnityEngine.InputSystem;
using UnityEngine.InputSystem.LowLevel;

namespace PeakNx
{
    public static unsafe class ConsolePad
    {
        [StructLayout(LayoutKind.Sequential)]
        struct Pad { public uint buttons; public float lx, ly, rx, ry, lt, rt; } // buttons use GamepadButton's bits

        [DllImport("peaknx")] static extern int peaknx_pad(out Pad pad);

        [DllImport("peaknx")] static extern void peaknx_rumble(float low, float high);

        [DllImport("peaknx")] static extern void peaknx_loading(int on);

        static Gamepad device;

        // Called by LoadingScreenHandler (see Patcher.cs): the console runs the CPU faster behind a loading screen.
        public static void Loading(bool on)
        {
            if (device != null) peaknx_loading(on ? 1 : 0);
        }

        public static void Boot()
        {
            try { peaknx_pad(out _); }
            catch (Exception e) { Debug.Log("[peak-nx] no console pad: " + e.GetType().Name); return; }
            device = InputSystem.AddDevice<Gamepad>("ConsolePad");
            QualitySettings.maxQueuedFrames = 1; // two or three waiting frames are half a second of input delay at low frame rates
            InputSystem.onBeforeUpdate += Feed;
            InputSystem.onDeviceCommand += Command;
            Debug.Log("[peak-nx] console pad connected");
        }

        // Gamepad.SetMotorSpeeds arrives here.
        static long? Command(InputDevice d, InputDeviceCommand* c)
        {
            if (d != device || c->type != new UnityEngine.InputSystem.Utilities.FourCC('R', 'M', 'B', 'L')) return null;
            var speeds = (float*)((byte*)c + 8); // DualMotorRumbleCommand is internal
            peaknx_rumble(speeds[0], speeds[1]);
            return InputDeviceCommand.GenericSuccess;
        }

        static void Feed()
        {
            if (peaknx_pad(out var p) == 0 || !device.added) return;
            InputSystem.QueueStateEvent(device, new GamepadState
            {
                buttons = p.buttons,
                leftStick = new Vector2(p.lx, p.ly),
                rightStick = new Vector2(p.rx, p.ry),
                leftTrigger = p.lt,
                rightTrigger = p.rt,
            });
        }
    }
}
