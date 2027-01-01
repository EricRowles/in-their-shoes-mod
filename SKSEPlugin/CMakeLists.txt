cmake_minimum_required(VERSION 3.25)

project(
    InTheirShoes
    VERSION 0.8.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# CommonLibSSE-NG configuration via Git submodule
set(BUILD_TESTS OFF CACHE BOOL "Disable CommonLibSSE unit tests" FORCE)
set(SKSE_SUPPORT_XBYAK ON CACHE BOOL "Enable Xbyak support" FORCE)
set(COMMONLIB_ENABLE_IPO OFF CACHE BOOL "Disable IPO to speed up builds" FORCE)
# SYSTEM: CommonLib's headers are external, so the plugin's warning level doesn't apply to them
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../extern/CommonLibSSE-NG" "${CMAKE_CURRENT_BINARY_DIR}/CommonLibSSE-NG" EXCLUDE_FROM_ALL SYSTEM)

add_library(${PROJECT_NAME} SHARED
    src/PCH.h
    src/main.cpp
    src/Forms.h
    src/Forms.cpp
    src/GameUtil.h
    src/HookUtil.h
    src/GameClock.h
    src/PlayerBusy.h
    src/PlayerBusy.cpp
    src/PlayerMoveSpeed.h
    src/PlayerMoveSpeed.cpp
    src/CombatAI.h
    src/CombatAI.cpp
    src/CombatDonor.h
    src/CombatDonor.cpp
    src/CombatAim.h
    src/CombatAim.cpp
    src/Session.h
    src/Settings.h
    src/Lifecycle.h
    src/Lifecycle.cpp
    src/ActorHooks.h
    src/ActorHooks.cpp
    src/ConditionHooks.h
    src/ConditionHooks.cpp
    src/SessionStash.h
    src/SessionStash.cpp
    src/AliasSwapManager.h
    src/AliasSwapManager.cpp
    src/FaceManager.h
    src/FaceManager.cpp
    src/RaceMenu.h
    src/RaceMenu.cpp
    src/NativeLookup.h
    src/LookMessages.h
    src/InventoryManager.h
    src/InventoryManager.cpp
    src/StatManager.h
    src/StatManager.cpp
    src/IdleAIManager.h
    src/IdleAIManager.cpp
    src/ForceGreet.h
    src/ForceGreet.cpp
    src/DonorActivity.h
    src/DonorActivity.cpp
    src/PackageUtil.h
    src/PackageRetarget.h
    src/PackageRetarget.cpp
    src/DialogueManager.h
    src/DialogueManager.cpp
    src/PlayerVoice.h
    src/PlayerVoice.cpp
    src/IdleChatter.h
    src/IdleChatter.cpp
    src/QuestConditions.h
    src/QuestConditions.cpp
    src/Papyrus.h
    src/Papyrus.cpp
    src/NativeRedirect.h
    src/NativeRedirect.cpp
    src/ScriptEventFilter.h
    src/ScriptEventFilter.cpp
    src/SerializationUtil.h
    src/Serialization.h
    src/Serialization.cpp
    src/ImpersonationManager.h
    src/ImpersonationManager.cpp
)

# The plugin version comes from project(VERSION) above
configure_file(cmake/Version.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/Version.h" @ONLY)

# Add-on for the Erin race: a plugin of its own, which talks to the main one through LookMessages.h
add_library(InTheirShoes_ErinRace SHARED
    addons/ErinRace/main.cpp
    addons/ErinRace/ErinRace.h
    addons/ErinRace/ErinRace.cpp
)

# Add-on for the Daegon and Kaeserius mod: guards a function of its plugin that crashes on the player
add_library(InTheirShoes_Daegon SHARED
    addons/Daegon/main.cpp
)

foreach(plugin ${PROJECT_NAME} InTheirShoes_ErinRace InTheirShoes_Daegon)
    target_include_directories(${plugin} PRIVATE
        src
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )
    target_link_libraries(${plugin} PRIVATE CommonLibSSE::CommonLibSSE)
    target_compile_options(${plugin} PRIVATE /W4)
    target_precompile_headers(${plugin} PRIVATE src/PCH.h)
    set_target_properties(${plugin} PROPERTIES OUTPUT_NAME "${plugin}" SUFFIX ".dll")
endforeach()
