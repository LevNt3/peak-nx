// config.txt: bench = island, with an optional ab = <words> (test builds; PlayTest.cs has the game's side)
// The game starts an offline run by itself, always on the same level, and looks from the beach at the mountain and out to sea
// in turn. Camera and sun stand still, AbTest measures. Any button ends it, the game closes afterwards, and nothing is saved.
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
    }

    public static class IslandRoute
    {
        public const int Level = 144, Rounds = 4;   // the level of all console measurements in December 2026
        // The islands run from the beach at -z to the peak at +z.
        static readonly (string name, float yaw, float pitch)[] Views = { ("mountain", 0, 15), ("away", 180, 0) };
        public static bool On => Environment.GetEnvironmentVariable("BENCH") == "island";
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
            AbTest.Restore();
            island.Release();
            Debug.Log("[peak-nx] route: " + why);
        }
    }
}
