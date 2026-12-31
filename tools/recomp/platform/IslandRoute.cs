// config.txt: bench = island, with an optional ab = <words> (test builds; PlayTest.cs has the game's side)
// The game starts an offline run by itself, always on the same level, and looks from the beach at the mountain and out to sea
// in turn. Camera and sun stand still, AbTest measures. Any button ends it, the game closes afterwards, and nothing is saved.
// bench = pictures, with ab = <words>: instead of measuring, the camera flies the same way without, with and again without each word,
// and the game keeps every frame. The third flight shows what differs anyway (waves, wind). Every flight begins at a round time of the
// game's clock, so the same flight of another start, with other settings in config.txt, has the same waves and wind.
using System;
using System.Collections;
using System.Collections.Generic;
using UnityEngine;

namespace PeakNx
{
    public interface IIsland
    {
        bool Ready { get; }                         // awake, on the ground, nothing loading
        string Problem { get; }                     // why it cannot go on, or null
        void Face(float yaw, float pitch);          // turns the player; pitch up is positive
        void Hold(float yaw, float pitch);          // camera and sun stand still from now on
        void Keep();                                // every frame
        void Release();                             // everything as it was; may be called at any time
        void Fly(float heading, float metres);      // the held camera, this far from its place, above the ground
        IEnumerator Picture(string file);           // appends this frame to a file; an empty frame ends the file
    }

    public static class IslandRoute
    {
        public const int Level = 144, Rounds = 4;   // the level of all console measurements in December 2026
        // The islands run from the beach at -z to the peak at +z.
        static readonly (string name, float yaw, float pitch)[] Views = { ("mountain", 0, 15), ("away", 180, 0) };
        // Towards the mountain, and along the beach with the mountain ahead.
        public static readonly (string name, float heading, int frames)[] Flights = { ("forward", 0, 120), ("beach", 90, 70) };
        public const int Rate = 12;                 // pictures for a second of the game: about what the Switch reaches there
        const float Speed = 6;                      // metres a second, a running player
        static string Bench => Environment.GetEnvironmentVariable("BENCH");
        public static bool Pictures => Bench == "pictures";
        public static bool On => Bench == "island" || Pictures;
        static bool running;

        // Ends with a line "route: done" or why not. The caller closes the game.
        public static IEnumerator Run(IIsland island)
        {
            float start = Time.realtimeSinceStartup;
            while (!island.Ready)
            {
                if (Time.realtimeSinceStartup - start > 60) { Stop(island, "the player did not get up"); yield break; }
                yield return null;
            }
            running = true;
            var words = AbTest.Words();
            if (Pictures) { yield return Film(island, words); Stop(island, "done"); yield break; }
            for (int round = 0; round < Rounds; round++)
                foreach (var v in Views)
                {
                    island.Release();
                    for (int i = 0; i < 60; i++) { island.Face(v.yaw, v.pitch); yield return null; }
                    island.Hold(v.yaw, v.pitch);
                    yield return AbTest.Round(words, v.name);
                }
            Stop(island, "done");
        }

        // The game's clock advances by the same step for every picture, however long it takes to keep one. So a cross-fade of half a
        // second is six pictures long here, as when somebody plays.
        static IEnumerator Film(IIsland island, List<string> words)
        {
            var view = Views[0];
            float slot = 0;
            foreach (var word in words)
                foreach (var f in Flights)
                {
                    island.Release();
                    for (int i = 0; i < 60; i++) { island.Face(view.yaw, view.pitch); yield return null; }
                    island.Hold(view.yaw, view.pitch);
                    for (int part = 0; part < 3; part++)
                    {
                        if (part == 1 && !AbTest.Switch(word)) { Debug.Log("[peak-nx] pictures: \"" + word + "\" changes nothing"); break; }
                        string file = f.name + "." + part + "." + (part == 1 ? word.Replace("=", "").Replace("+", "-") : "plain");
                        slot = Slot(slot);
                        yield return Clock(slot);
                        Time.captureDeltaTime = 1f / Rate;
                        island.Fly(f.heading, 0);
                        for (int i = 0; i < 30; i++) yield return null;
                        for (int i = 0; i < f.frames; i++)
                        {
                            island.Fly(f.heading, i * Speed / Rate);
                            yield return null;
                            yield return island.Picture(file);
                        }
                        yield return island.Picture(null);
                        Time.captureDeltaTime = 0;
                        AbTest.Restore();
                        Debug.Log("[peak-nx] pictures: " + file);
                    }
                }
        }

        // Lets the game's clock run up to the next flight's time: 300 s after the start of the game for the first, then every 30 s.
        // shortcut: if a start needs more than 300 s to the beach the first is at 600; the log says which it was.
        static IEnumerator Clock(float slot)
        {
            while (slot - Time.time > 0.0001f)
            {
                Time.captureDeltaTime = Mathf.Min(0.2f, slot - Time.time);
                yield return null;
            }
            Debug.Log("[peak-nx] pictures: the clock is at " + Time.time);
        }
        static float Slot(float last) => last == 0 ? 300 * Mathf.Ceil(Time.time / 300) : last + 30 * Mathf.Max(1, Mathf.Ceil((Time.time - last) / 30));

        // Call every frame. True: it has to end now, and everything has been put back; stop the coroutine and close the game.
        public static bool Ended(IIsland island, bool button)
        {
            string why = button ? "a button was pressed" : running ? island.Problem : null;
            if (why == null) { if (running) island.Keep(); return false; }
            Stop(island, why);
            return true;
        }

        static void Stop(IIsland island, string why)
        {
            running = false;
            Time.captureDeltaTime = 0;
            AbTest.Restore();
            island.Release();
            Debug.Log("[peak-nx] route: " + why);
        }
    }
}
