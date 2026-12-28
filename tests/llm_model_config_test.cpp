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
        {"settings", {{"llmProviderId", "custom"}}},
        {"llmPresets",
         {{"custom",
           {{"endpoint", "https://example.test/v1/chat/completions"},
            {"apiKey", "secret"},
            {"apiFormat", "openai"},
            {"currentModel", "chat-model"},
            {"correctionModel", "correction-model"}}}}}};

    const auto chat = loadLlmConfigFromDocument(document);
    const auto correction = loadCorrectionLlmConfigFromDocument(document);
    require(chat.model == "chat-model",
            "chat should use the provider's selected model");
    require(correction.model == "correction-model",
            "voice correction should use the correction model");
    require(chat.endpoint == correction.endpoint &&
                chat.apiKey == correction.apiKey &&
                chat.apiFormat == correction.apiFormat,
            "provider endpoint, key and format are shared");

    // Without a separate correction model, correction follows the chat model.
    auto fallbackDocument = document;
    fallbackDocument["llmPresets"]["custom"].erase("correctionModel");
    require(loadCorrectionLlmConfigFromDocument(fallbackDocument).model ==
                "chat-model",
            "missing correctionModel should fall back to currentModel");
    fallbackDocument["llmPresets"]["custom"]["correctionModel"] = "";
    require(loadCorrectionLlmConfigFromDocument(fallbackDocument).model ==
                "chat-model",
            "empty correctionModel should fall back to currentModel");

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
    // the voice correction model.
    auto updated = store.updateLlmProvider(
        LlmProviderUpdate{"https://example.test/v1/chat/completions",
                          "chat-model-2", std::nullopt});
    require(updated.has_value(), "chat model update should succeed");
    require(loadLlmConfig(store).model == "chat-model-2",
            "chat should follow the newly selected model");
    require(loadCorrectionLlmConfig(store).model == "correction-model",
            "chat model update must leave correction model untouched");

    // Saving settings updates both models independently.
    LlmProviderUpdate settingsUpdate;
    settingsUpdate.endpoint = "https://example.test/v1/chat/completions";
    settingsUpdate.model = "chat-model-2";
    settingsUpdate.correctionModel = "correction-model-2";
    require(store.updateLlmProvider(settingsUpdate).has_value(),
            "correction model update should succeed");
    require(loadLlmConfig(store).model == "chat-model-2" &&
                loadCorrectionLlmConfig(store).model == "correction-model-2",
            "chat and correction models should be stored separately");

    // The separation survives a reload from disk.
    ConfigStore reloaded(document, userPath);
    require(reloaded.load(error), "saved config should reload");
    require(loadLlmConfig(reloaded).model == "chat-model-2",
            "reloaded chat model should persist");
    require(loadCorrectionLlmConfig(reloaded).model == "correction-model-2",
            "reloaded correction model should persist");

    // Overlong correction models are rejected without touching the store.
    LlmProviderUpdate invalid = settingsUpdate;
    invalid.correctionModel = std::string(257, 'x');
    require(!store.updateLlmProvider(invalid).has_value(),
            "overlong correction model should be rejected");
    require(loadCorrectionLlmConfig(store).model == "correction-model-2",
            "rejected update should not change the stored model");

    // A legacy provider with only currentModel keeps that model for voice
    // correction when the chat model is switched.
    auto legacyDocument = document;
    legacyDocument["llmPresets"]["custom"].erase("correctionModel");
    ConfigStore legacyStore(legacyDocument, root / "legacy.json");
    require(legacyStore.load(error), "legacy config should load");
    require(legacyStore
                .updateLlmProvider(
                    LlmProviderUpdate{"https://example.test/v1/chat/completions",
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
