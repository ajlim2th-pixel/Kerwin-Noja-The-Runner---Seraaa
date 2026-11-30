#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>

#include <emscripten/emscripten.h>
#include <raylib.h>

EM_JS(int, LoadBestScore, (), {
    try {
        const score = Number(localStorage.getItem('night-runner.best'));
        return Number.isInteger(score) && score > 0 && score <= 2147483647 ? score : 0;
    } catch {
        return 0;
    }
});

EM_JS(void, SaveBestScore, (int score), {
    try {
        const key = 'night-runner.best';
        const saved = Number(localStorage.getItem(key));
        if (!Number.isInteger(saved) || saved > 2147483647 || score > saved) {
            localStorage.setItem(key, String(score));
        }
    } catch {
        // Keep the in-memory best score when browser storage is unavailable.
    }
});

namespace {

constexpr int screenWidth = 800;
constexpr int screenHeight = 400;
constexpr int groundY = 300;
constexpr int trackSpacing = 64;
constexpr float jumpSpeed = 600.0f;
constexpr float gravity = 1600.0f;
constexpr float startSpeed = 310.0f;
constexpr float maxSpeed = 540.0f;
constexpr float carSpeedMultiplier = 1.18f;
constexpr float stumbleSpeedMultiplier = 0.62f;
constexpr float stumbleDuration = 3.2f;
constexpr float maxPhysicsStep = 1.0f / 120.0f;
constexpr float pixelsPerPoint = 24.0f;
constexpr int scoreMilestone = 100;
constexpr Rectangle startPlayer{96.0f, groundY - 36.0f, 32.0f, 36.0f};
constexpr Rectangle soundButton{665.0f, 29.0f, 107.0f, 38.0f};
constexpr float entryX = screenWidth + 64.0f;
constexpr float chaserStartX = -4.0f;
constexpr float chaserSurgeX = 34.0f;
constexpr int chaserCount = 3;

constexpr Color background{18, 18, 18, 255};
constexpr Color floorColor{24, 24, 24, 255};
constexpr Color textColor{242, 242, 239, 255};
constexpr Color mutedText{173, 173, 165, 255};
constexpr Color playerColor{145, 238, 196, 255};
constexpr Color stumbleColor{247, 214, 118, 255};
constexpr Color dustColor{169, 190, 179, 255};

enum class RunState { Ready, Running, Crashed };
enum class HazardKind { Crocodile, Car, Cloud };
enum class RunnerArtMode { Auto, Static, ThreeFrameSheet };
enum class Effect { Jump, Stumble, GameOver, Milestone };

constexpr std::array effectNames{"jump", "croc_stumble", "gameover", "score_milestone"};

// Sprite configuration. Hitboxes use fractions of the trimmed sprite bounds.
constexpr RunnerArtMode runnerArtMode = RunnerArtMode::Auto;
constexpr bool showHitboxes = false;
constexpr int runnerFrameWidth = 64;
constexpr int runnerFrameHeight = 72;
constexpr int runnerFrameCount = 3;
constexpr Rectangle crocodileHitbox{0.05f, 0.13f, 0.90f, 0.85f};
constexpr Rectangle carHitbox{0.07f, 0.07f, 0.86f, 0.91f};
constexpr Rectangle cloudHitbox{0.12f, 0.08f, 0.76f, 0.82f};
constexpr Rectangle chaserHitbox{0.18f, 0.12f, 0.64f, 0.84f};

constexpr bool IsNormalizedHitbox(Rectangle box) {
    return box.x >= 0.0f && box.y >= 0.0f && box.width > 0.0f && box.height > 0.0f &&
           box.x + box.width <= 1.0f && box.y + box.height <= 1.0f;
}

static_assert(IsNormalizedHitbox(crocodileHitbox) && IsNormalizedHitbox(carHitbox) &&
              IsNormalizedHitbox(cloudHitbox) && IsNormalizedHitbox(chaserHitbox),
              "Hitboxes must fit within the sprite bounds");

struct HazardArt {
    const char* filename;
    Rectangle hitbox;
};

constexpr std::array hazardArt{
    HazardArt{"croc", crocodileHitbox}, HazardArt{"car", carHitbox}, HazardArt{"cloud", cloudHitbox}
};

struct Sprite {
    Texture2D texture{};
    Rectangle content{};
};

struct Hazard {
    HazardKind kind;
    Rectangle bounds;
    bool contacted = false;
};

struct DustParticle {
    Vector2 position;
    Vector2 velocity;
    float lifetime;
    float remaining;
    float radius;
};

// Introduce the chase mechanic first, then show the two lethal hazards.
constexpr std::array openingHazards{
    HazardKind::Crocodile, HazardKind::Crocodile, HazardKind::Car, HazardKind::Cloud
};

RunState state = RunState::Ready;
Rectangle player = startPlayer;
std::deque<Hazard> hazards;
std::size_t nextOpeningHazard = 0;
HazardKind nextHazard = openingHazards.front();
float verticalSpeed = 0.0f;
bool grounded = true;
float stumbleRemaining = 0.0f;
float chaserX = chaserStartX;
const char* crashMessage = "";
double distance = 0.0;
int score = 0;
int bestScore = 0;
float milestoneFlash = 0.0f;
Sprite runnerSprite;
std::array<Sprite, hazardArt.size()> hazardSprites;
Sprite chaserSprite;
bool runnerHasSheet = false;
std::array<Sound, effectNames.size()> sounds{};
bool audioInitAttempted = false;
bool muted = false;
bool jumpPressed = false;
std::array<DustParticle, 40> dust{};
std::size_t nextDust = 0;

unsigned char* LoadEncodedAsset(const char* path, int& byteCount) {
    char* encoded = LoadFileText(path);
    if (encoded == nullptr) return nullptr;

    encoded[std::strcspn(encoded, "\r\n")] = '\0';
    unsigned char* bytes = DecodeDataBase64(reinterpret_cast<const unsigned char*>(encoded), &byteCount);
    UnloadFileText(encoded);
    return bytes;
}

Sound LoadEffect(const char* name) {
    const char* path = TextFormat("/assets/%s.wav", name);
    if (FileExists(path)) {
        const Sound custom = LoadSound(path);
        if (IsSoundValid(custom)) return custom;
    }

    int byteCount = 0;
    unsigned char* bytes = LoadEncodedAsset(TextFormat("/assets/starter/%s.wav.b64", name), byteCount);
    if (bytes == nullptr) return {};
    const Wave wave = LoadWaveFromMemory(".wav", bytes, byteCount);
    MemFree(bytes);
    if (!IsWaveValid(wave)) return {};

    const Sound sound = LoadSoundFromWave(wave);
    UnloadWave(wave);
    return sound;
}

void InitGameAudio() {
    if (audioInitAttempted) return;
    audioInitAttempted = true;

    // The browser calls this synchronously from a trusted key or pointer event.
    InitAudioDevice();
    if (!IsAudioDeviceReady()) return;

    for (std::size_t i = 0; i < sounds.size(); ++i) sounds[i] = LoadEffect(effectNames[i]);
    SetMasterVolume(muted ? 0.0f : 0.8f);
}

void PlayEffect(Effect effect) {
    const Sound sound = sounds[static_cast<std::size_t>(effect)];
    if (!muted && IsSoundValid(sound)) PlaySound(sound);
}

void ToggleMute() {
    muted = !muted;
    if (!muted) InitGameAudio();
    if (!IsAudioDeviceReady()) return;

    SetMasterVolume(muted ? 0.0f : 0.8f);
    if (muted) {
        for (const Sound sound : sounds) {
            if (IsSoundValid(sound)) StopSound(sound);
        }
    }
}

void EmitDust(bool landing) {
    const int count = landing ? 10 : 6;
    for (int i = 0; i < count; ++i) {
        const float spread = static_cast<float>(i) / (count - 1);
        const float lifetime = 0.24f + 0.035f * (i % 4);
        dust[nextDust] = {{player.x + player.width * (0.25f + 0.5f * spread), groundY - 2.0f},
                          {-112.0f + (landing ? 135.0f : 85.0f) * spread, -29.0f - 9.0f * (i % 5)},
                          lifetime, lifetime, 1.4f + 0.6f * (i % 3)};
        nextDust = (nextDust + 1) % dust.size();
    }
}

void UpdateDust(float dt) {
    for (DustParticle& particle : dust) {
        if (particle.remaining <= 0.0f) continue;
        particle.remaining -= dt;
        particle.position.x += particle.velocity.x * dt;
        particle.position.y += particle.velocity.y * dt;
        particle.velocity.y += 235.0f * dt;
        if (particle.position.y >= groundY) particle.remaining = 0.0f;
    }
}

Sprite CreateSprite(Image image) {
    if (!IsImageValid(image)) return {};

    Sprite sprite;
    sprite.content = GetImageAlphaBorder(image, 0.08f);
    if (sprite.content.width > 0.0f && sprite.content.height > 0.0f) {
        sprite.texture = LoadTextureFromImage(image);
        if (IsTextureValid(sprite.texture)) SetTextureFilter(sprite.texture, TEXTURE_FILTER_BILINEAR);
    }
    UnloadImage(image);
    return sprite;
}

Sprite LoadCustomSprite(const char* name) {
    const char* path = TextFormat("/assets/%s.png", name);
    if (!FileExists(path)) return {};

    const Sprite sprite = CreateSprite(LoadImage(path));
    if (!IsTextureValid(sprite.texture)) TraceLog(LOG_WARNING, "SPRITES: Using starter art for %s", name);
    return sprite;
}

Sprite LoadStarterSprite(const char* name) {
    int byteCount = 0;
    unsigned char* png = LoadEncodedAsset(TextFormat("/assets/starter/%s.png.b64", name), byteCount);
    if (png == nullptr) return {};

    const Sprite sprite = CreateSprite(LoadImageFromMemory(".png", png, byteCount));
    MemFree(png);
    return sprite;
}

Sprite LoadSprite(const char* name) {
    const Sprite custom = LoadCustomSprite(name);
    return IsTextureValid(custom.texture) ? custom : LoadStarterSprite(name);
}

bool IsRunnerSheet(Texture2D texture, RunnerArtMode mode) {
    if (mode == RunnerArtMode::Static || texture.width < runnerFrameCount ||
        texture.width % runnerFrameCount != 0) return false;

    const int frameWidth = texture.width / runnerFrameCount;
    return mode == RunnerArtMode::ThreeFrameSheet ||
           frameWidth * runnerFrameHeight == texture.height * runnerFrameWidth;
}

void LoadSprites() {
    runnerSprite = LoadCustomSprite("runner");
    if (IsTextureValid(runnerSprite.texture)) {
        runnerHasSheet = IsRunnerSheet(runnerSprite.texture, runnerArtMode);
    } else {
        runnerSprite = LoadStarterSprite("runner");
        runnerHasSheet = IsRunnerSheet(runnerSprite.texture, RunnerArtMode::Auto);
    }

    for (std::size_t i = 0; i < hazardArt.size(); ++i) {
        hazardSprites[i] = LoadSprite(hazardArt[i].filename);
    }
    chaserSprite = LoadSprite("chasers");
}

Rectangle FitHitbox(Rectangle bounds, Rectangle fit) {
    return {bounds.x + bounds.width * fit.x, bounds.y + bounds.height * fit.y,
            bounds.width * fit.width, bounds.height * fit.height};
}

Rectangle HazardHitbox(const Hazard& hazard) {
    return FitHitbox(hazard.bounds, hazardArt[static_cast<std::size_t>(hazard.kind)].hitbox);
}

Rectangle ChaserBounds(int index) {
    const float height = 42.0f + (index % 2) * 6.0f;
    return {chaserX + index * 16.0f, groundY - height, 24.0f, height};
}

constexpr float HazardSpeedMultiplier(HazardKind kind) {
    return kind == HazardKind::Car ? carSpeedMultiplier : 1.0f;
}

constexpr float MinimumGap(HazardKind next) {
    // After the previous hazard clears the player, leave time for a full jump
    // plus 0.10 seconds before the next hazard can reach them at top speed.
    constexpr float recoveryTime = 2.0f * jumpSpeed / gravity + 0.10f;
    return startPlayer.width + maxSpeed * HazardSpeedMultiplier(next) * recoveryTime;
}

Hazard MakeHazard(HazardKind kind, float x) {
    switch (kind) {
        case HazardKind::Crocodile: return {kind, {x, groundY - 18.0f, 44.0f, 18.0f}};
        case HazardKind::Car: return {kind, {x, groundY - 54.0f, 54.0f, 54.0f}};
        // The cloud is above the standing player and extends across the jump apex.
        case HazardKind::Cloud: return {kind, {x, groundY - 126.0f, 76.0f, 69.0f}};
    }
    return {kind, {}};
}

void SpawnHazard() {
    float x = entryX;
    if (!hazards.empty()) {
        const Rectangle& previous = hazards.back().bounds;
        x = previous.x + previous.width + MinimumGap(nextHazard);
        if (x > entryX) return;
    }

    hazards.push_back(MakeHazard(nextHazard, x));
    if (nextOpeningHazard + 1 < openingHazards.size()) {
        nextHazard = openingHazards[++nextOpeningHazard];
    } else {
        nextHazard = static_cast<HazardKind>(GetRandomValue(0, 2));
    }
}

void ResetRun() {
    player = startPlayer;
    hazards.clear();
    nextOpeningHazard = 0;
    nextHazard = openingHazards.front();
    SpawnHazard();
    verticalSpeed = 0.0f;
    grounded = true;
    stumbleRemaining = 0.0f;
    chaserX = chaserStartX;
    crashMessage = "";
    distance = 0.0;
    score = 0;
    milestoneFlash = 0.0f;
    dust = {};
    nextDust = 0;
    const Sound previousGameOver = sounds[static_cast<std::size_t>(Effect::GameOver)];
    if (IsSoundValid(previousGameOver)) StopSound(previousGameOver);
    state = RunState::Running;
}

void EndRun(const char* message) {
    state = RunState::Crashed;
    crashMessage = message;
    PlayEffect(Effect::GameOver);
    if (score > bestScore) {
        bestScore = score;
        SaveBestScore(bestScore);
    }
}

void HandleContact(Hazard& hazard) {
    hazard.contacted = true;
    switch (hazard.kind) {
        case HazardKind::Crocodile:
            if (stumbleRemaining > 0.0f) {
                const Rectangle lead = FitHitbox(ChaserBounds(chaserCount - 1), chaserHitbox);
                chaserX += player.x + std::min(lead.width / 2.0f, 4.0f) - (lead.x + lead.width);
                EndRun("Caught by the chasers");
            } else {
                stumbleRemaining = stumbleDuration;
                PlayEffect(Effect::Stumble);
            }
            break;
        case HazardKind::Car: EndRun("Hit by a car"); break;
        case HazardKind::Cloud: EndRun("Hit a storm cloud"); break;
    }
}

void StepRun(float dt) {
    if (!grounded) {
        player.y += verticalSpeed * dt + 0.5f * gravity * dt * dt;
        verticalSpeed += gravity * dt;
        if (player.y >= startPlayer.y && verticalSpeed >= 0.0f) {
            player.y = startPlayer.y;
            verticalSpeed = 0.0f;
            grounded = true;
            EmitDust(true);
        }
    }

    const bool stumbling = stumbleRemaining > 0.0f;
    const float targetX = stumbling ? chaserSurgeX : chaserStartX;
    chaserX += std::clamp(targetX - chaserX, -70.0f * dt, 160.0f * dt);

    const float normalSpeed = std::min(startSpeed + score * 1.4f, maxSpeed);
    const float speed = stumbling ? normalSpeed * stumbleSpeedMultiplier : normalSpeed;
    const float travel = speed * dt;
    const int previousMilestone = score / scoreMilestone;
    distance += travel;
    score = static_cast<int>(distance / pixelsPerPoint);
    if (score / scoreMilestone > previousMilestone) {
        PlayEffect(Effect::Milestone);
        milestoneFlash = 0.45f;
    }
    stumbleRemaining = std::max(0.0f, stumbleRemaining - dt);

    for (std::size_t i = 0; i < hazards.size(); ++i) {
        Hazard& hazard = hazards[i];
        hazard.bounds.x -= travel * HazardSpeedMultiplier(hazard.kind);
        if (i > 0) {
            const Rectangle& previous = hazards[i - 1].bounds;
            // Faster cars can close a gap only while a safe gap remains.
            hazard.bounds.x = std::max(hazard.bounds.x,
                                       previous.x + previous.width + MinimumGap(hazard.kind));
        }
        if (!hazard.contacted && CheckCollisionRecs(player, HazardHitbox(hazard))) {
            HandleContact(hazard);
            if (state == RunState::Crashed) return;
        }
    }

    while (!hazards.empty() && hazards.front().bounds.x + hazards.front().bounds.width <= 0.0f) {
        hazards.pop_front();
    }
    SpawnHazard();
}

void UpdateRun(bool actionPressed, float dt) {
    if (state != RunState::Running) {
        if (!actionPressed) return;
        ResetRun();
    }

    if (actionPressed && grounded) {
        verticalSpeed = -jumpSpeed;
        grounded = false;
        PlayEffect(Effect::Jump);
        EmitDust(false);
    }

    while (dt > 0.0f && state == RunState::Running) {
        const float step = std::min(dt, maxPhysicsStep);
        StepRun(step);
        dt -= step;
    }
}

void DrawCentered(const char* text, int y, int size, Color color) {
    DrawText(text, (screenWidth - MeasureText(text, size)) / 2, y, size, color);
}

struct Building {
    int x;
    int width;
    int height;
};

template <std::size_t count>
void DrawSkyline(const std::array<Building, count>& buildings, float speed, Color silhouette, Color window) {
    constexpr int tileWidth = 640;
    const int offset = static_cast<int>(std::fmod(distance * speed, tileWidth));
    for (int tile = -offset; tile < screenWidth; tile += tileWidth) {
        for (const Building& building : buildings) {
            const int x = tile + building.x;
            const int top = groundY - building.height;
            DrawRectangle(x, top, building.width, building.height, silhouette);
            DrawRectangle(x + 5, top - 3, building.width - 10, 3, silhouette);
            for (int y = top + 10; y < groundY - 10; y += 11) {
                DrawRectangle(x + 8, y, 4, 2, window);
                if (building.width >= 30) DrawRectangle(x + 20, y, 5, 2, window);
            }
        }
    }
}

void DrawParallax() {
    constexpr std::array farBuildings{
        Building{6, 37, 60}, Building{43, 54, 84}, Building{104, 35, 113}, Building{145, 72, 72},
        Building{230, 47, 97}, Building{283, 65, 69}, Building{368, 46, 90}, Building{430, 70, 76},
        Building{507, 58, 108}, Building{569, 65, 64}
    };
    constexpr std::array nearBuildings{
        Building{4, 75, 29}, Building{94, 32, 51}, Building{139, 56, 34}, Building{215, 39, 64},
        Building{254, 63, 42}, Building{330, 98, 27}, Building{453, 41, 47}, Building{494, 66, 35},
        Building{585, 47, 55}
    };

    DrawRectangleGradientV(0, 0, screenWidth, groundY, background, Color{31, 31, 45, 255});
    const int starOffset = static_cast<int>(std::fmod(distance * 0.045, screenWidth));
    for (int i = 0; i < 23; ++i) {
        const int x = (i * 149 + 21 + screenWidth - starOffset) % screenWidth;
        const int y = 86 + (i * 83) % 96;
        DrawRectangle(x, y, i % 7 == 0 ? 2 : 1, 1, Color{66, 68, 86, 255});
    }
    DrawSkyline(farBuildings, 0.17f, Color{35, 36, 50, 255}, Color{45, 47, 62, 255});
    DrawSkyline(nearBuildings, 0.36f, Color{28, 34, 43, 255}, Color{54, 60, 71, 255});
}

void DrawDust() {
    for (const DustParticle& particle : dust) {
        if (particle.remaining <= 0.0f) continue;
        const float opacity = particle.remaining / particle.lifetime;
        DrawCircleV(particle.position, particle.radius * (1.4f - 0.4f * opacity), Fade(dustColor, 0.77f * opacity));
    }
}

void DrawSoundButton() {
    const Color ink = muted ? mutedText : playerColor;
    DrawRectangleRounded(soundButton, 0.32f, 6, Color{25, 30, 36, 255});
    DrawRectangleRoundedLinesEx(soundButton, 0.32f, 6, 1.0f, Color{65, 76, 87, 255});
    DrawRectangle(676, 45, 4, 6, ink);
    DrawTriangle({679.0f, 47.0f}, {686.0f, 55.0f}, {686.0f, 41.0f}, ink);
    if (muted) {
        DrawLineEx({690.0f, 45.0f}, {696.0f, 51.0f}, 1.5f, ink);
        DrawLineEx({690.0f, 51.0f}, {696.0f, 45.0f}, 1.5f, ink);
    } else {
        DrawLine(689, 45, 691, 48, ink);
        DrawLine(691, 48, 689, 51, ink);
        DrawLine(692, 42, 696, 48, ink);
        DrawLine(696, 48, 692, 54, ink);
    }
    DrawText(muted ? "Muted" : "Sound on", 702, 41, 15, ink);
}

void DrawScore(const char* label, int value, int x, Color color) {
    const char* number = TextFormat("%05d", value);
    const int width = MeasureText(number, 30);
    const int size = width > 104 ? 30 * 104 / width : 30;
    DrawText(label, x, 24, 16, mutedText);
    DrawText(number, x, 44, size, color);
}

void DrawGameOverOverlay() {
    constexpr Rectangle card{198.0f, 104.0f, 404.0f, 164.0f};
    DrawRectangle(0, 82, screenWidth, screenHeight - 82, Color{8, 10, 14, 158});
    DrawRectangleRounded(card, 0.15f, 8, Color{23, 27, 35, 255});
    DrawRectangleRoundedLinesEx(card, 0.15f, 8, 1.0f, Color{63, 78, 90, 255});
    DrawCentered("Game over", 123, 42, textColor);
    DrawCentered(crashMessage, 176, 23, mutedText);
    DrawRectangleRounded({225.0f, 214.0f, 350.0f, 35.0f}, 0.34f, 6, Color{35, 57, 55, 255});
    DrawCentered("Space, click, or tap to restart", 222, 20, playerColor);
}

void DrawHazard(const Hazard& hazard) {
    const Sprite& sprite = hazardSprites[static_cast<std::size_t>(hazard.kind)];
    DrawTexturePro(sprite.texture, sprite.content, hazard.bounds, {0.0f, 0.0f}, 0.0f, WHITE);
    if (showHitboxes) DrawRectangleLinesEx(HazardHitbox(hazard), 1.0f, stumbleColor);
}

void DrawChasers() {
    for (int i = 0; i < chaserCount; ++i) {
        const Rectangle bounds = ChaserBounds(i);
        const float stride = state == RunState::Running
            ? static_cast<float>(std::sin(distance * 0.12 + i * 2.0)) : 0.0f;
        const Rectangle dest{bounds.x + bounds.width / 2.0f,
                             groundY - 2.0f * std::abs(stride), bounds.width, bounds.height};
        DrawTexturePro(chaserSprite.texture, chaserSprite.content, dest,
                       {dest.width / 2.0f, dest.height}, 5.0f * stride, WHITE);
        if (showHitboxes) DrawRectangleLinesEx(FitHitbox(bounds, chaserHitbox), 1.0f, stumbleColor);
    }
}

void DrawRunner() {
    Rectangle source = runnerSprite.content;
    float tilt = 0.0f;
    float bob = 0.0f;
    float xScale = 1.0f;
    float yScale = 1.0f;
    const float cycle = static_cast<float>(std::fmod(distance, 64.0) / 64.0);

    if (runnerHasSheet) {
        const int frame = grounded ? static_cast<int>(cycle * 2.0f) : 2;
        const float width = static_cast<float>(runnerSprite.texture.width / runnerFrameCount);
        source = {frame * width, 0.0f, width, static_cast<float>(runnerSprite.texture.height)};
    } else if (!grounded) {
        const float speedRatio = std::clamp(verticalSpeed / jumpSpeed, -1.0f, 1.0f);
        const float stretch = 0.24f * std::abs(speedRatio) - 0.08f;
        tilt = 7.0f * speedRatio;
        xScale -= 0.7f * stretch;
        yScale += stretch;
    } else if (state == RunState::Running) {
        const float stride = std::sin(cycle * 2.0f * PI);
        tilt = 5.0f * stride;
        bob = -2.0f * std::abs(stride);
    }

    Color tint = WHITE;
    if (stumbleRemaining > 0.0f) {
        const float flinch = std::clamp((stumbleDuration - stumbleRemaining) / 0.30f, 0.0f, 1.0f);
        tilt -= 20.0f * std::sin(flinch * PI);
        tint = {255, 213, 155, 255};
    }

    const Rectangle dest{player.x + player.width / 2.0f, player.y + player.height + bob,
                         player.width * xScale, player.height * yScale};
    DrawTexturePro(runnerSprite.texture, source, dest, {dest.width / 2.0f, dest.height}, tilt, tint);
    if (showHitboxes) DrawRectangleLinesEx(player, 1.0f, playerColor);
}

void DrawRun() {
    BeginDrawing();
    ClearBackground(background);
    DrawParallax();

    DrawRectangle(0, groundY, screenWidth, screenHeight - groundY, floorColor);
    DrawRectangle(0, groundY, screenWidth, 2, textColor);
    const int trackOffset = static_cast<int>(std::fmod(distance, trackSpacing));
    for (int x = -trackOffset; x < screenWidth; x += trackSpacing) {
        DrawRectangle(x, groundY + 13, 20, 2, Color{98, 98, 91, 255});
    }

    for (const Hazard& hazard : hazards) DrawHazard(hazard);
    DrawChasers();
    DrawDust();
    DrawRunner();

    DrawRectangle(0, 0, screenWidth, 82, Color{16, 19, 25, 255});
    DrawLine(0, 81, screenWidth, 81, Color{48, 53, 64, 255});
    DrawText("NIGHT RUNNER", 28, 31, 30, textColor);
    DrawScore("SCORE", score, 414, milestoneFlash > 0.0f ? playerColor : textColor);
    DrawScore("BEST", std::max(score, bestScore), 537, playerColor);
    DrawSoundButton();

    if (state == RunState::Ready) {
        DrawCentered("Ready to run?", 141, 42, textColor);
        DrawCentered("Space, click, or tap to start", 195, 26, mutedText);
        DrawCentered("Jump crocodiles and cars. Run under clouds.", 350, 24, mutedText);
    } else if (state == RunState::Crashed) {
        DrawGameOverOverlay();
    } else if (stumbleRemaining > 0.0f) {
        DrawCentered("Stumbling - chasers closing in", 350, 24, stumbleColor);
    } else {
        DrawCentered("Space, click, or tap to jump", 350, 24, mutedText);
    }

    EndDrawing();
}

void Frame() {
    // Limit the step after a suspended tab or a slow frame.
    const float dt = std::min(GetFrameTime(), 1.0f / 30.0f);
    UpdateDust(dt);
    milestoneFlash = std::max(0.0f, milestoneFlash - dt);
    const bool actionPressed = jumpPressed;
    jumpPressed = false;
    UpdateRun(actionPressed, dt);
    DrawRun();
}

}  // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void NightRunnerJump() {
    InitGameAudio();
    jumpPressed = true;
}

extern "C" EMSCRIPTEN_KEEPALIVE void NightRunnerToggleMute() {
    ToggleMute();
}

extern "C" EMSCRIPTEN_KEEPALIVE void NightRunnerPointer(float x, float y) {
    if (CheckCollisionPointRec({x, y}, soundButton)) ToggleMute();
    else NightRunnerJump();
}

int main() {
    InitWindow(screenWidth, screenHeight, "Night Runner");
    LoadSprites();
    bestScore = LoadBestScore();
    emscripten_set_main_loop(Frame, 0, true);
}
