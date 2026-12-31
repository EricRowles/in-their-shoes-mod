#pragma once

namespace InTheirShoes {

    // ForceGreet packages the idle player runs: it greets the puppet instead of itself, which opens self-dialogue, and
    // the package ends once that conversation has. IdleAIManager calls these on the main thread.
    namespace ForceGreet {
        void InstallHooks();

        // Whether the package, or its template, has a ForceGreet procedure
        bool IsForceGreet(const RE::TESPackage* a_pkg);

        // Idle AI engaged: a package that already tried to open self-dialogue may try again
        void AllowNewAttempt();
        // While idle AI runs: opens self-dialogue when the player's greet package has brought it to the puppet
        void GreetPuppetInRange();
        // The package that opened the conversation has greeted: its procedure now reports done
        void OnSelfDialogueEnded();
        // Lets a greeted package greet again once its scene has ended or the player runs another package
        void ReleaseGreetedPackage();

        void Clear();
    }

}
