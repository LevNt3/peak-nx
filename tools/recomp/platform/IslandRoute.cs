// config.txt: bench = island, with an optional ab = <words> (test builds; PlayTest.cs has the game's side)
// The game starts an offline run by itself, always on the same level, and looks from the beach at the mountain and out to sea
// in turn. Camera and sun stand still, AbTest measures. Any button ends it, the game closes afterwards, and nothing is saved.
// bench = pictures, with ab = <words>: instead of measuring, the camera flies the same way without, with and again without each word,
// and the game keeps every frame. The third flight shows what differs anyway (waves, wind). Every flight begins at a round time of the
// game's clock, so the same flight of another start, with other settings in config.txt, has the same waves and wind.
// bench = turns: from the sea to the mountain and back, Turns times. The GPU was lost at this turn twice (gpu_fault.c).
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
        public const int Level = 144, Rounds = 3, Turns = 60;   // the level of all console measurements in December 2026
        // The islands run from the beach at -z to the peak at +z.
        static readonly (string name, float yaw, float pitch)[] Views = { ("mountain", 0, 15), ("away", 180, 0) };
        // Towards the mountain, and along the beach with the mountain ahead.
        public static readonly (string name, float heading, int frames)[] Flights = { ("forward", 0, 120), ("beach", 90, 70) };
        public const int Rate = 12;                 // pictures for a second of the game: about what the Switch reaches there
        const float Speed = 6;                      // metres a second, a running player
        static string Bench => Environment.GetEnvironmentVariable("BENCH");
        public static bool Pictures => Bench == "pictures";
        public static bool Turning => Bench == "turns";
        public static bool On => Bench == "island" || Pictures || Turning;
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
            // hold = <seconds>: the first word for so long at the mountain, instead of the rounds.
            if (float.TryParse(Environment.GetEnvironmentVariable("PEAKNX_HOLD"), out float hold) && words.Count > 0)
            {
                yield return Look(island, Views[0]);
                yield return AbTest.Hold(words, Views[0].name, hold);
                Stop(island, "done");
                yield break;
            }
            // Both losses came after a long part at the sea, so every fourth one is long.
            for (int turn = 1; Turning && turn <= Turns; turn++)
            {
                yield return Look(island, Views[1]);
                yield return AbTest.Stay(turn % 4 == 0 ? 500 : 60, "turn " + turn);
                yield return Look(island, Views[0]);
                for (int i = 0; i < 10; i++) yield return null;
            }
            for (int round = 0; !Turning && round < Rounds; round++)
                foreach (var v in Views)
                {
                    yield return Look(island, v);
                    yield return AbTest.Round(words, v.name);
                }
            Stop(island, "done");
        }

        static IEnumerator Look(IIsland island, (string name, float yaw, float pitch) v)
        {
            island.Release();
            for (int i = 0; i < 60; i++) { island.Face(v.yaw, v.pitch); yield return null; }
            island.Hold(v.yaw, v.pitch);
        }

        // The game's clock advances by the same step for every picture, however long it takes to keep one. So a cross-fade of half a
        // second is six pictures long here, as when somebody plays.
        static IEnumerator Film(IIsland island, List<string> words)
        {
            var view = Views[0];
            float slot = 0;
            foreach (var word in words)
            {
                if (word == "early_prepass=1")
                {
                    yield return Look(island, view);
                    slot = Slot(slot);
                    yield return Stills(island, word, slot);
                    Time.timeScale = 1;
                    continue;
                }
                foreach (var f in Flights)
                {
                    yield return Look(island, view);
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
        }

        // Lets the game's clock run up to the next flight's time: 180 s after the start of the game for the first, then every 30 s.
        // shortcut: if a start needs more than 180 s to the beach the first is at 360; the log says which it was.
        static IEnumerator Clock(float slot)
        {
            while (slot - Time.time > 0.0001f)
            {
                Time.captureDeltaTime = Mathf.Min(0.2f, slot - Time.time);
                yield return null;
            }
            Debug.Log("[peak-nx] pictures: the clock is at " + Time.time);
        }
        static float Slot(float last) => last == 0 ? 180 * Mathf.Ceil(Time.time / 180) : last + 30 * Mathf.Max(1, Mathf.Ceil((Time.time - last) / 30));

        // For a word that should change nothing at all: the clock stands still at three places, and each is kept without the word, with it, without,
        // with and without. The upscaler shifts the picture by a pattern of frames, so all are taken at the same point of it, when it has settled.
        // far_mesh needs the clock (the engine fades between lists) and is filmed.
        const int Still = 64;
        static IEnumerator Stills(IIsland island, string word, float slot)
        {
            yield return Clock(slot);
            Time.captureDeltaTime = 0;
            Time.timeScale = 0;
            var f = Flights[0];
            for (int place = 0; place < 3; place++)
            {
                island.Fly(f.heading, place * f.frames * Speed / Rate / 3);
                for (int part = 0; part < 5; part++)
                {
                    if (part % 2 == 1 && !AbTest.Switch(word)) { Debug.Log("[peak-nx] pictures: \"" + word + "\" changes nothing"); yield break; }
                    for (int i = 0; i < Still || Time.frameCount % Still != 0; i++) yield return null;
                    yield return island.Picture("still." + place + "." + part + "." + (part % 2 == 1 ? word.Replace("=", "") : "plain"));
                    AbTest.Restore();
                }
            }
            yield return island.Picture(null);
            Time.timeScale = 1;
            Debug.Log("[peak-nx] pictures: stills");
        }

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
            Time.timeScale = 1;
            AbTest.ClocksOff();
            island.Release();
            Debug.Log("[peak-nx] route: " + why);
        }
    }
}
