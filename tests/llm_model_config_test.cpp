#include "core/config_store.h"
#include "core/llm_service.h"

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>

int main()
{
    using namespace zenny::core;
    const auto require = [](bool value, const char *message) {
        if (!value) {
            throw std::runtime_error(message);
        }
    };

    const nlohmann::json document = {
        {"settings",
         {{"llmProviderId", "chat-provider"},
          {"llmCorrectionProviderId", "voice-provider"}}},
        {"llmPresets",
         {{"chat-provider",
           {{"endpoint", "https://chat.example.test/v1/chat/completions"},
            {"apiKey", "chat-secret"},
            {"apiFormat", "openai"},
            {"currentModel", "chat-model"},
            {"correctionModel", "chat-provider-correction-model"}}},
          {"voice-provider",
           {{"endpoint", "https://voice.example.test/v1/chat/completions"},
            {"apiKey", "voice-secret"},
            {"apiFormat", "openai"},
            {"currentModel", "voice-default-model"},
            {"correctionModel", "voice-correction-model"}}}}}};

    const auto chat = loadLlmConfigFromDocument(document);
    const auto correction = loadCorrectionLlmConfigFromDocument(document);
    require(chat.model == "chat-model",
            "chat should use the provider's selected model");
    require(chat.endpoint == "https://chat.example.test/v1/chat/completions" &&
                chat.apiKey == "chat-secret",
            "chat should use the configured chat provider");
    require(correction.model == "voice-correction-model",
            "voice correction should use the correction model");
    require(correction.endpoint ==
                    "https://voice.example.test/v1/chat/completions" &&
                correction.apiKey == "voice-secret",
            "voice correction should use its own provider");
    require(effectiveLlmCorrectionProviderId(document) == "voice-provider",
            "voice correction provider should be resolved from settings");

    // Without a correction provider or a correction model, voice correction
    // follows the chat provider and its selected model.
    auto fallbackDocument = document;
    fallbackDocument["settings"].erase("llmCorrectionProviderId");
    require(effectiveLlmCorrectionProviderId(fallbackDocument) ==
                "chat-provider",
            "missing correction provider should fall back to chat provider");
    require(loadCorrectionLlmConfigFromDocument(fallbackDocument).model ==
                "chat-provider-correction-model",
            "missing correction provider should load the chat provider");
    fallbackDocument["settings"]["llmCorrectionProviderId"] = "missing";
    require(effectiveLlmCorrectionProviderId(fallbackDocument) ==
                "chat-provider",
            "unknown correction provider should fall back to chat provider");

    auto modelFallbackDocument = document;
    modelFallbackDocument["llmPresets"]["voice-provider"].erase(
        "correctionModel");
    require(loadCorrectionLlmConfigFromDocument(modelFallbackDocument).model ==
                "voice-default-model",
            "missing correctionModel should fall back to that provider's "
            "currentModel");
    modelFallbackDocument["llmPresets"]["voice-provider"]["correctionModel"] =
        "";
    require(loadCorrectionLlmConfigFromDocument(modelFallbackDocument).model ==
                "voice-default-model",
            "empty correctionModel should fall back to that provider's "
            "currentModel");

    const auto root =
        std::filesystem::temp_directory_path() /
        ("zenny-llm-model-config-test-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));

    struct Cleanup
    {
        std::filesystem::path path;

        ~Cleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{root};

    const auto userPath = root / "config.json";

    ConfigStore store(document, userPath);
    std::string error;
    require(store.load(error), "defaults should load");

    // Switching the chat model (as the chat page picker does) must not change
    // the voice correction provider or model.
    auto updated = store.updateLlmProvider(
        LlmProviderUpdate{"https://chat.example.test/v1/chat/completions",
                          "chat-model-2", std::nullopt});
    require(updated.has_value(), "chat model update should succeed");
    require(loadLlmConfig(store).model == "chat-model-2",
            "chat should follow the newly selected model");
    require(loadCorrectionLlmConfig(store).model == "voice-correction-model" &&
                effectiveLlmCorrectionProviderId(store.document()) ==
                    "voice-provider",
            "chat model update must leave correction provider and model "
            "untouched");

    // Saving the voice correction settings can point at another provider.
    require(
        store.updateLlmCorrectionConfig("chat-provider", "chat-correction-2")
            .has_value(),
        "correction config update should succeed");
    auto correction2 = loadCorrectionLlmConfig(store);
    require(correction2.model == "chat-correction-2" &&
                correction2.endpoint ==
                    "https://chat.example.test/v1/chat/completions" &&
                correction2.apiKey == "chat-secret",
            "correction config should switch provider and model");
    require(loadLlmConfig(store).model == "chat-model-2",
            "chat config must stay unchanged");

    require(
        store.updateLlmCorrectionConfig("voice-provider", "voice-correction-2")
            .has_value(),
        "second correction config update should succeed");
    require(loadCorrectionLlmConfig(store).model == "voice-correction-2" &&
                loadCorrectionLlmConfig(store).endpoint ==
                    "https://voice.example.test/v1/chat/completions",
            "correction config should switch back to the voice provider");

    // The separation survives a reload from disk.
    ConfigStore reloaded(document, userPath);
    require(reloaded.load(error), "saved config should reload");
    require(loadLlmConfig(reloaded).model == "chat-model-2" &&
                loadLlmConfig(reloaded).endpoint ==
                    "https://chat.example.test/v1/chat/completions",
            "reloaded chat config should persist");
    require(loadCorrectionLlmConfig(reloaded).model == "voice-correction-2" &&
                effectiveLlmCorrectionProviderId(reloaded.document()) ==
                    "voice-provider",
            "reloaded correction config should persist");

    // Invalid correction updates are rejected without touching the store.
    require(
        !store
             .updateLlmCorrectionConfig("voice-provider", std::string(257, 'x'))
             .has_value(),
        "overlong correction model should be rejected");
    require(!store.updateLlmCorrectionConfig("unknown-provider", "model")
                 .has_value(),
            "unknown correction provider should be rejected");
    require(loadCorrectionLlmConfig(store).model == "voice-correction-2",
            "rejected updates should not change the stored config");

    // A legacy provider with only currentModel keeps that model for voice
    // correction when the chat model is switched.
    auto legacyDocument = document;
    legacyDocument["settings"].erase("llmCorrectionProviderId");
    legacyDocument["llmPresets"] = {
        {"chat-provider",
         {{"endpoint", "https://chat.example.test/v1/chat/completions"},
          {"apiKey", "chat-secret"},
          {"apiFormat", "openai"},
          {"currentModel", "chat-model"}}}};
    ConfigStore legacyStore(legacyDocument, root / "legacy.json");
    require(legacyStore.load(error), "legacy config should load");
    require(legacyStore
                .updateLlmProvider(LlmProviderUpdate{
                    "https://chat.example.test/v1/chat/completions",
                    "chat-model-2", std::nullopt})
                .has_value(),
            "legacy chat model update should succeed");
    require(loadLlmConfig(legacyStore).model == "chat-model-2",
            "legacy chat model should update");
    require(loadCorrectionLlmConfig(legacyStore).model == "chat-model",
            "legacy correction model should stay on the previously selected "
            "model");
    return 0;
}
