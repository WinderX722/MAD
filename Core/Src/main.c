/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "adc.h"
#include "spi.h"
#include "tim.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "songs.h"

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
#include "ILI9341_STM32_Driver.h"
#include "ILI9341_GFX.h"

typedef enum {
    STATE_START,
    STATE_SELECT,
    STATE_PLAYING,
    STATE_RESULT,
    STATE_GAME_OVER
} GameState;

typedef struct {
    uint16_t r;
    uint16_t g;
    uint16_t b;
} ComboLightColor; /* RGB channels normalized to 0..1000. */

volatile GameState current_state = STATE_START;
volatile bool state_changed = true;

// ตัวแปร Debounce และเมนู
uint32_t last_button_press = 0;
uint8_t selected_song = 0;

// แฟล็กสำหรับรับค่าปุ่มกดจาก Interrupt มาประมวลผลใน Main
volatile bool btn_pressed[4] = {false, false, false, false};

uint32_t score = 0;
uint32_t perfect_count = 0;
#define FEVER_HITS_REQUIRED 50U
#define FEVER_DURATION_MS 10000U
static bool fever_active = false;
static uint32_t fever_charge = 0;
static uint32_t fever_started = 0;
static uint32_t fever_last_frame = 0;
static uint16_t fever_drawn_width = 255U;
static uint16_t fever_drawn_color = 0;
uint32_t combo = 0;
uint32_t max_combo = 0;
uint32_t feedback_until = 0;
const uint32_t all_songs = SONG_COUNT;
volatile uint32_t global_time = 0;

#define MAX_NOTES 1000
#define NOTE_AREA_TOP 100
#define PERFECT_WINDOW_MS 100
#define GREAT_WINDOW_MS   250
#define COMBO_BORDER_WIDTH 3
#define NOTE_DRAW_BOTTOM 320

typedef struct {
    uint32_t hit_time;
    uint8_t lane;
    uint16_t freq;        // เพิ่ม: ความถี่เสียงของโน้ตตัวนี้
    volatile bool active;
    volatile bool hit;
    volatile int16_t y;
    int16_t last_y;
} Note;

Note beatmap[MAX_NOTES];
int note_count = 0;



uint32_t buzzer_stop_time = 0;

/* Written before TIM4 starts; read by TIM4 interrupt. */
volatile float fall_speed = 0.15f;
const int16_t HIT_LINE_Y = 280;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
static uint16_t speed_percent = 100;
static uint16_t displayed_speed = 0;
static volatile bool combo_border_enabled = true;
static bool combo_border_valid = false;
static uint16_t combo_border_color = BLACK;
static uint32_t combo_preview_started = 0;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MPU_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* Each note spans its lane's 40-pixel width. Cache one RGB565 value per row.
 * Compose overlapping notes first, then update only changed runs of rows.
 * Rectangle size API keeps all writes within X=20..224 and Y=100..319. */
#define NOTE_RENDER_ROWS (320 - NOTE_AREA_TOP)
static uint16_t note_previous_rows[4][NOTE_RENDER_ROWS];
static uint16_t note_next_rows[4][NOTE_RENDER_ROWS];

static void Notes_RenderReset(void)
{
    /* Called after the screen is cleared at the start of each game. */
    memset(note_previous_rows, 0, sizeof(note_previous_rows));
}

static void Notes_Render(uint32_t frame_time)
{
    memset(note_next_rows, 0, sizeof(note_next_rows));
    uint16_t color = fever_active ? YELLOW : CYAN;
    for (int i = 0; i < note_count; ++i) {
        if (beatmap[i].hit || !beatmap[i].active || beatmap[i].lane >= 4U)
            continue;
        int32_t remaining = (int32_t)beatmap[i].hit_time - (int32_t)frame_time;
        int32_t top = HIT_LINE_Y - (int32_t)(remaining * fall_speed);
        int32_t bottom = top + 15; /* Exclusive end; 15 pixels tall. */
        if (bottom <= NOTE_AREA_TOP || top >= 320) continue;
        if (top < NOTE_AREA_TOP) top = NOTE_AREA_TOP;
        if (bottom > 320) bottom = 320;
        for (int32_t y = top; y < bottom; ++y)
            note_next_rows[beatmap[i].lane][y - NOTE_AREA_TOP] = color;
    }
    for (uint16_t lane = 0; lane < 4; ++lane) {
        uint16_t row = 0;
        while (row < NOTE_RENDER_ROWS) {
            if (note_previous_rows[lane][row] == note_next_rows[lane][row]) {
                ++row;
                continue;
            }
            uint16_t first = row;
            uint16_t fill = note_next_rows[lane][row];
            do {
                note_previous_rows[lane][row] = fill;
                ++row;
            } while (row < NOTE_RENDER_ROWS &&
                     note_next_rows[lane][row] == fill &&
                     note_previous_rows[lane][row] != fill);
            ILI9341_Draw_Rectangle(20 + lane * 55, NOTE_AREA_TOP + first,
                                  40, row - first, fill);
        }
    }
}


/* Result screen: RGB565 colors and 6x8 font cells. */
#define RESULT_GRAY   ((uint16_t)0x8410)
#define RESULT_BLUE   ((uint16_t)0x867F)
#define RESULT_PURPLE ((uint16_t)0xB81F)
#define RESULT_PINK   ((uint16_t)0xFC18)

static uint32_t result_rainbow_started = 0;
static uint32_t result_last_frame = 0;
static bool result_all_perfect = false;
static bool result_ss = false;

typedef struct {
    const char *grade;
    uint16_t color;
    bool full_combo;
    bool all_perfect;
} ResultInfo;

static ResultInfo Result_Evaluate(uint32_t points, uint32_t combo_max,
                                  uint32_t total_notes, uint32_t perfect_hits)
{
    ResultInfo info = {"D", RESULT_GRAY, false, false};
    if (total_notes == 0U) return info;

    uint64_t full_score = (uint64_t)total_notes * 100U;
    info.full_combo = (combo_max == total_notes);
    info.all_perfect = (perfect_hits == total_notes);

    /* Compare exact percentages: no rounding of 99.x% to SS. */
    uint64_t scaled_score = (uint64_t)points * 100U;
    if ((uint64_t)points >= full_score) {
        info.grade = "SS";
        info.color = YELLOW;
    } else if (scaled_score > full_score * 80U) {
        info.grade = "S";
        info.color = YELLOW;
    } else if (scaled_score > full_score * 60U) {
        info.grade = "A";
        info.color = RESULT_PURPLE;
    } else if (scaled_score > full_score * 40U) {
        info.grade = "B";
        info.color = RESULT_BLUE;
    } else if (scaled_score > full_score * 20U) {
        info.grade = "C";
        info.color = GREEN;
    }
    return info;
}

static void Result_DrawCentered(const char *text, uint16_t y,
                                uint16_t color, uint16_t size)
{
    uint32_t width = (uint32_t)strlen(text) * 6U * size;
    uint16_t x = (width < 240U) ? (uint16_t)((240U - width) / 2U) : 0U;
    ILI9341_Draw_Text(text, x, y, color, size, BLACK);
}

static uint16_t Result_RainbowColor(uint32_t elapsed)
{
    /* One smooth rainbow cycle every 3072 ms. */
    uint32_t phase = (elapsed / 2U) % 1536U;
    uint32_t part = phase / 256U;
    uint16_t up = (uint16_t)(phase % 256U);
    uint16_t down = 255U - up;
    uint16_t r = 0, g = 0, b = 0;
    switch (part) {
        case 0: r = 255; g = up;   break;
        case 1: r = down; g = 255; break;
        case 2: g = 255; b = up;   break;
        case 3: g = down; b = 255; break;
        case 4: r = up; b = 255;   break;
        default: r = 255; b = down; break;
    }
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void Fever_Update(void)
{
    if (fever_active && (uint32_t)(HAL_GetTick() - fever_started) >= FEVER_DURATION_MS) {
        fever_active = false;
        fever_charge = 0;
        combo_border_valid = false;
    }
}

static void Fever_Reset(void)
{
    fever_active = false;
    fever_charge = 0;
    fever_started = 0;
    fever_drawn_width = 255U;
    fever_drawn_color = 0;
    fever_last_frame = 0;
    perfect_count = 0;
    combo_border_valid = false;
}

static void Fever_AwardHit(bool perfect)
{
    Fever_Update();
    uint32_t base = perfect ? 100U : 50U;
    score += fever_active ? (base * 3U / 2U) : base;
    if (perfect) ++perfect_count;
    /* The 50th hit fills the gauge; bonus begins with subsequent hits.
     * Hits during Fever do not charge the next Fever. Misses do not reset charge. */
    if (!fever_active && ++fever_charge >= FEVER_HITS_REQUIRED) {
        fever_charge = FEVER_HITS_REQUIRED;
        fever_active = true;
        fever_started = HAL_GetTick();
        fever_last_frame = fever_started - 50U;
        combo_border_valid = false;
    }
}

static void Fever_Draw(void)
{
    uint32_t now = HAL_GetTick();
    uint16_t width = (uint16_t)(78U * fever_charge / FEVER_HITS_REQUIRED);
    uint16_t color = WHITE;
    if (fever_active) {
        if ((uint32_t)(now - fever_last_frame) < 50U) return;
        fever_last_frame = now;
        width = 78U;
        color = Result_RainbowColor((uint32_t)(now - fever_started));
    }
    if (width == fever_drawn_width && color == fever_drawn_color) return;
    /* Empty gauge has no outline/background other than the black screen. */
    if (fever_drawn_width == 255U || width < fever_drawn_width)
        ILI9341_Draw_Filled_Rectangle_Coord(155, 38, 233, 50, BLACK);
    if (width > 0U)
        ILI9341_Draw_Filled_Rectangle_Coord(155, 38, 155 + width, 50, color);
    fever_drawn_width = width;
    fever_drawn_color = color;
}

static void Result_Draw(void)
{
    ResultInfo info = Result_Evaluate(score, max_combo,
                                     note_count > 0 ? (uint32_t)note_count : 0U,
                                     perfect_count);
    char buf[32];
    result_all_perfect = info.all_perfect;
    result_ss = (strcmp(info.grade, "SS") == 0);
    result_rainbow_started = HAL_GetTick();
    result_last_frame = result_rainbow_started;

    Result_DrawCentered("RESULT", 28, YELLOW, 3);
    snprintf(buf, sizeof(buf), "SCORE: %lu", (unsigned long)score);
    Result_DrawCentered(buf, 80, WHITE, 2);
    snprintf(buf, sizeof(buf), "MAX COMBO: %lu", (unsigned long)max_combo);
    Result_DrawCentered(buf, 116, WHITE, 2);

    uint16_t grade_color = result_ss ? Result_RainbowColor(0) : info.color;
    Result_DrawCentered(info.grade, 154, grade_color, 8);
    if (info.all_perfect)
        Result_DrawCentered("ALL PERFECT", 228, grade_color, 2);
    else if (info.full_combo)
        Result_DrawCentered("FULL COMBO", 228, RESULT_PINK, 2);
    Result_DrawCentered("PRESS TO RETURN", 250, GREEN, 2);
}

static void Result_Animate(void)
{
    if (!result_ss && !result_all_perfect) return;
    uint32_t now = HAL_GetTick();
    if ((uint32_t)(now - result_last_frame) < 80U) return;
    result_last_frame = now;
    uint16_t color = Result_RainbowColor((uint32_t)(now - result_rainbow_started));
    /* Repaint only the fixed text areas, without clearing the whole screen. */
    if (result_ss) Result_DrawCentered("SS", 154, color, 8);
    if (result_all_perfect) Result_DrawCentered("ALL PERFECT", 228, color, 2);
}


static ComboLightColor Combo_Light_Color(uint32_t streak, uint32_t total)
{
    ComboLightColor color = {0, 0, 0};
    if (streak == 0U || total == 0U)
        return color;

    if (streak > total) streak = total;

    /* Percentage with two decimal places: 0..10000 means 0..100%. */
    uint32_t percent_x100 = (uint32_t)(((uint64_t)streak * 10000U) / total);
    uint16_t brightness = (uint16_t)(300U + (700U * percent_x100) / 10000U);

    if (percent_x100 <= 3333U)
        color.g = brightness;
    else if (percent_x100 <= 6666U)
        color.g = color.b = brightness;
    else
        color.r = color.b = brightness;

    return color;
}

static void Combo_Border_Draw(ComboLightColor light)
{
    uint16_t color = BLACK;
    if (current_state == STATE_PLAYING && fever_active)
        color = Result_RainbowColor((uint32_t)(HAL_GetTick() - fever_started));
    else if (combo_border_enabled)
        color = (uint16_t)((((uint32_t)light.r * 31U / 1000U) << 11)
                         | (((uint32_t)light.g * 63U / 1000U) << 5)
                         | ((uint32_t)light.b * 31U / 1000U));

    if (combo_border_valid && color == combo_border_color)
        return;

    /* Only the left/right edges; no horizontal bars. */
    ILI9341_Draw_Rectangle(0, 0, COMBO_BORDER_WIDTH, 320, color);
    ILI9341_Draw_Rectangle(240 - COMBO_BORDER_WIDTH, 0,
                          COMBO_BORDER_WIDTH, 320, color);

    combo_border_color = color;
    combo_border_valid = true;
}

static void Combo_Border_Update(void)
{
    Combo_Border_Draw(Combo_Light_Color(combo,
        note_count > 0 ? (uint32_t)note_count : 0U));
}

static void Speed_ReadADC(void)
{
    static uint32_t last_read = 0;
    static float filtered_adc = 0.0f;
    static bool initialized = false;

    uint32_t now = HAL_GetTick();

    /* Sample at most once every 50 ms. */
    if (initialized && (uint32_t)(now - last_read) < 50U)
        return;

    last_read = now;

    if (HAL_ADC_Start(&hadc1) != HAL_OK)
        return;

    if (HAL_ADC_PollForConversion(&hadc1, 2U) != HAL_OK)
    {
        HAL_ADC_Stop(&hadc1);
        return;  /* Keep the previous setting on failure. */
    }

    uint32_t raw = HAL_ADC_GetValue(&hadc1);
    HAL_ADC_Stop(&hadc1);

    if (!initialized)
    {
        filtered_adc = (float)raw;
        initialized = true;
    }
    else
    {
        /* Smooth noise from the potentiometer. */
        filtered_adc += 0.25f * ((float)raw - filtered_adc);
    }

    /* 0..4095 -> 75..200%, in steps of 5%. */
    uint32_t filtered = (uint32_t)(filtered_adc + 0.5f);
    uint32_t step = (filtered * 25U + 2047U) / 4095U;

    speed_percent = (uint16_t)(75U + step * 5U);
}

static void Speed_Draw(void)
{
    if (displayed_speed == speed_percent)
        return;

    char text[24];

    /* Integer formatting: no printf float support needed. */
    snprintf(text, sizeof(text), "SPEED: %u.%02ux",
             (unsigned int)(speed_percent / 100U),
             (unsigned int)(speed_percent % 100U));

    ILI9341_Draw_Filled_Rectangle_Coord(
        20, 195, 225, 225, BLACK);

    ILI9341_Draw_Text(text, 30, 200, YELLOW, 2, BLACK);

    displayed_speed = speed_percent;
}

void Load_Song(int song_index) {
    if (song_index < 0 || (uint32_t)song_index >= SONG_COUNT) {
        song_index = 0;
    }
    const SongNote *current_song = song_data[song_index];
    note_count = (int)song_note_counts[song_index];
    if (note_count > MAX_NOTES) {
        note_count = MAX_NOTES;
    }

    // คัดลอกข้อมูลจาก Array เพลงลงระบบเกม
    for(int i = 0; i < note_count; i++) {
        beatmap[i].hit_time = current_song[i].hit_time;
        beatmap[i].lane = current_song[i].lane;
        beatmap[i].freq = current_song[i].freq; // ดึงความถี่มาเก็บไว้
        beatmap[i].active = false;
        beatmap[i].hit = false;
        beatmap[i].y = -20;
        beatmap[i].last_y = -20;
    }
}

// ฟังก์ชันสำหรับเล่นเสียง Buzzer แบบระบุความถี่
void Play_Buzzer(uint16_t freq) {
    if (freq > 0) {
        uint32_t timer_clock = 1000000; // 1 MHz จาก Prescaler 99
        uint32_t arr_value = timer_clock / freq;

        // เคลียร์ตัวนับเป็น 0 ทุกครั้งที่เปลี่ยนความถี่ เพื่อป้องกัน Timer ค้าง
        __HAL_TIM_SET_COUNTER(&htim2, 0);

        __HAL_TIM_SET_AUTORELOAD(&htim2, arr_value);
        __HAL_TIM_SET_COMPARE(&htim2, TIM_CHANNEL_1, arr_value / 2); // 50% Duty Cycle สั่งเกิดเสียง

        HAL_TIM_PWM_Start(&htim2, TIM_CHANNEL_1); // ให้เริ่มทำงานถ้ายังไม่เปิด

        buzzer_stop_time = global_time + 150; // ให้เสียงดัง 150 ms
    }
}

void Update_Combo_Display(void)
{
    char combo_buf[20];

    // ลบพื้นที่ Combo เดิม
    ILI9341_Draw_Filled_Rectangle_Coord(
        5, 35, 150, 60, BLACK
    );

    sprintf(combo_buf, "COMBO: %lu", combo);

    ILI9341_Draw_Text(
        combo_buf,
        5,
        35,
        WHITE,
        2,
        BLACK
    );
}

void Show_Hit_Feedback(const char *text)
{
    uint16_t color = WHITE;

    if (strcmp(text, "PERFECT!") == 0)
    {
        color = YELLOW;
    }
    else if (strcmp(text, "GREAT!") == 0)
    {
        color = GREEN;
    }
    else if (strcmp(text, "MISS!") == 0)
    {
        color = RED;
    }

    // ลบข้อความเก่า
    ILI9341_Draw_Filled_Rectangle_Coord(
        40, 65, 200, 95, BLACK
    );

    // คำนวณ X ให้อยู่กลางจอ
    uint16_t text_width = strlen(text) * 12;
    uint16_t x = (240 - text_width) / 2;

    ILI9341_Draw_Text(
        text,
        x,
        70,
        color,
        2,
        BLACK
    );

    feedback_until = HAL_GetTick() + 1000;
}

void RGB_SetColor(uint16_t r, uint16_t g, uint16_t b)
{
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_1, r);
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_2, g);
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_4, b);
}

static void Combo_LED_Draw(ComboLightColor light)
{
    uint32_t period = __HAL_TIM_GET_AUTORELOAD(&htim3) + 1U;
    RGB_SetColor((uint16_t)(light.r * period / 1000U),
                 (uint16_t)(light.g * period / 1000U),
                 (uint16_t)(light.b * period / 1000U));
}

void Update_RGB_By_Combo(uint32_t current_combo)
{
    Combo_LED_Draw(Combo_Light_Color(current_combo,
        note_count > 0 ? (uint32_t)note_count : 0U));
}

static void Combo_Preview_Update(void)
{
    ComboLightColor light = {0, 0, 0};
    if (combo_border_enabled)
    {
        /* Preview all three colors without changing the real score/combo. */
        static const uint32_t preview_percent[] = {20U, 50U, 85U};
        uint32_t stage = ((uint32_t)(HAL_GetTick() - combo_preview_started)
                          / 800U) % 3U;
        light = Combo_Light_Color(preview_percent[stage], 100U);
    }
    Combo_Border_Draw(light);
    Combo_LED_Draw(light);
}
#define STARTING_LIVES 10U
static uint8_t lives = STARTING_LIVES;
static uint8_t displayed_lives = 255U;
static uint32_t end_game_timer = 0;

static void Lives_Draw(void)
{
    if (displayed_lives == lives) return;
    static const uint16_t heart_rows[] = {
        0x0E70, 0x3FFC, 0x7FFE, 0x7FFE, 0x7FFE,
        0x3FFC, 0x1FF8, 0x0FF0, 0x07E0, 0x03C0, 0x0180
    };
    /* Score ends at X=149; reserve X=178..234 for the life HUD. */
    ILI9341_Draw_Filled_Rectangle_Coord(178, 6, 234, 29, BLACK);
    for (uint16_t y = 0; y < 11; ++y) {
        for (uint16_t x = 0; x < 16; ++x) {
            if (heart_rows[y] & (0x8000U >> x)) {
                ILI9341_Draw_Filled_Rectangle_Coord(
                    181 + x, 11 + y, 182 + x, 12 + y, RED);
            }
        }
    }
    char text[4];
    snprintf(text, sizeof(text), "%u", (unsigned int)lives);
    ILI9341_Draw_Text(text, 204, 10, WHITE, 2, BLACK);
    displayed_lives = lives;
}

static void Lives_Reset(void)
{
    lives = STARTING_LIVES;
    displayed_lives = 255U;
    end_game_timer = 0;
    Lives_Draw();
}

static void Lives_Lose(void)
{
    Fever_Update();
    if (current_state != STATE_PLAYING || lives == 0U || fever_active) return;
    --lives;
    Lives_Draw();
    if (lives != 0U) return;

    current_state = STATE_GAME_OVER;
    state_changed = true;
    HAL_TIM_Base_Stop_IT(&htim4);
    uint32_t current_arr = __HAL_TIM_GET_AUTORELOAD(&htim2);
    __HAL_TIM_SET_COMPARE(&htim2, TIM_CHANNEL_1, current_arr);
    buzzer_stop_time = 0;
    feedback_until = 0;
    end_game_timer = 0;
    for (int i = 0; i < 4; ++i) btn_pressed[i] = false;
    RGB_SetColor(0, 0, 0);
}


/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MPU Configuration--------------------------------------------------------*/
  MPU_Config();

  /* Enable the CPU Cache */

  /* Enable I-Cache---------------------------------------------------------*/
  SCB_EnableICache();

  /* Enable D-Cache---------------------------------------------------------*/
  SCB_EnableDCache();

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_SPI5_Init();
  MX_TIM2_Init();
  MX_TIM4_Init();
  MX_TIM3_Init();
  MX_ADC1_Init();
  /* USER CODE BEGIN 2 */
  ILI9341_Init(); // เริ่มต้นจอ LCD
  ILI9341_Set_Rotation(SCREEN_VERTICAL_1); // ตั้งจอแนวตั้ง
  ILI9341_Fill_Screen(BLACK); // ถมจอดำ
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_1);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_2);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_4);
  RGB_SetColor(0, 0, 0);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
      if (state_changed) {
          state_changed = false;
          ILI9341_Fill_Screen(BLACK);
          combo_border_valid = false;

          if (current_state == STATE_START) {
              // MAD RHYTHM (10 ตัวอักษร Size 3 = กว้าง 180px) -> X=(240-180)/2 = 30
              ILI9341_Draw_Text("MAD RHYTHM", 30, 100, WHITE, 3, BLACK);
              ILI9341_Draw_Text("PRESS TO START", 36, 160, GREEN, 2, BLACK);
              RGB_SetColor(0, 0, 0);
          }
          else if (current_state == STATE_SELECT) {
              displayed_speed = 0;  /* Redraw after the screen is cleared. */
              combo_preview_started = HAL_GetTick();

              ILI9341_Draw_Text("SELECT SONG", 54, 30, YELLOW, 2, BLACK);

              // ลูกศรขึ้น: ปลายแหลมด้านบน
              for (int i = 0; i < 10; i++) {
                  ILI9341_Draw_Filled_Rectangle_Coord(
                      120 - i, 85 + i,
                      121 + i, 86 + i,
                      CYAN
                  );
              }

              // ก้านลูกศรขึ้น
              ILI9341_Draw_Filled_Rectangle_Coord(
                  118, 95, 123, 105, CYAN
              );

              // แสดงชื่อเพลงที่เลือก
              ILI9341_Draw_Text(
                  song_names[selected_song],
                  10, 120,
                  CYAN, 2, BLACK
              );

              // ก้านลูกศรลง
              ILI9341_Draw_Filled_Rectangle_Coord(
                  118, 150, 123, 160, CYAN
              );

              // ลูกศรลง: ปลายแหลมด้านล่าง
              for (int i = 0; i < 10; i++) {
                  ILI9341_Draw_Filled_Rectangle_Coord(
                      111 + i, 160 + i,
                      130 - i, 161 + i,
                      CYAN
                  );
              }

              ILI9341_Draw_Text("Btn1:OK 2:Dn 3:Up", 18, 250, GREEN, 2, BLACK);
              ILI9341_Draw_Text(
                  combo_border_enabled ? "Btn4: EDGE ON" : "Btn4: EDGE OFF",
                  30, 230, combo_border_enabled ? CYAN : WHITE, 2, BLACK);
          }
          else if (current_state == STATE_PLAYING) {
              Fever_Reset();
              Lives_Reset();
              score = 0;
              combo = 0;
              max_combo = 0;
              feedback_until = 0;

              fall_speed = 0.15f * ((float)speed_percent / 100.0f);

              Load_Song(selected_song);
              Notes_RenderReset();

              for(int i = 0; i < 4; i++)
                  btn_pressed[i] = false;

              global_time = 0;

              HAL_TIM_Base_Start_IT(&htim4);

              Update_Combo_Display();
              Fever_Draw();
              Update_RGB_By_Combo(combo);

              ILI9341_Draw_Horizontal_Line(
                  COMBO_BORDER_WIDTH,
                  HIT_LINE_Y,
                  240 - 2 * COMBO_BORDER_WIDTH,
                  RED
              );
          }
          else if (current_state == STATE_GAME_OVER) {
              Result_DrawCentered("GAME OVER", 100, RED, 4);
              Result_DrawCentered("PRESS TO RETURN", 180, GREEN, 2);
          }
          else if (current_state == STATE_RESULT) {
              HAL_TIM_Base_Stop_IT(&htim4);
              uint32_t current_arr = __HAL_TIM_GET_AUTORELOAD(&htim2);
              __HAL_TIM_SET_COMPARE(&htim2, TIM_CHANNEL_1, current_arr);
              buzzer_stop_time = 0;
              RGB_SetColor(0, 0, 0);

              Result_Draw();
          }
      }

      if (current_state == STATE_SELECT)
      {
          Speed_ReadADC();
          Speed_Draw();
          Combo_Preview_Update();
      }

      if (current_state == STATE_RESULT && !state_changed) {
          Result_Animate();
      }

      if (current_state == STATE_PLAYING && !state_changed) {
          Fever_Update();
          if (feedback_until != 0 &&
              HAL_GetTick() >= feedback_until)
          {
              ILI9341_Draw_Filled_Rectangle_Coord(
                  40, 65, 200, 95, BLACK
              );

              feedback_until = 0;
          }

          // --- ตรวจสอบและปิดเสียง Buzzer เมื่อครบเวลา ---
          if (buzzer_stop_time > 0 && global_time >= buzzer_stop_time) {
              uint32_t current_arr = __HAL_TIM_GET_AUTORELOAD(&htim2);
              __HAL_TIM_SET_COMPARE(&htim2, TIM_CHANNEL_1, current_arr);
              buzzer_stop_time = 0;
          }

          bool all_notes_done = true;
          const uint32_t frame_time = global_time;
          /* One time snapshot for input, expiry and rendering this frame. */
          for (int i = 0; i < note_count; ++i) {
              if (!beatmap[i].hit) {
                  int32_t remaining = (int32_t)beatmap[i].hit_time - (int32_t)frame_time;
                  if (remaining * fall_speed <= HIT_LINE_Y + 20)
                      beatmap[i].active = true;
              }
          }

          // --- ส่วนที่ 1: ตรวจสอบการกดปุ่ม (EXTI) ---
          for (int lane = 0; lane < 4; lane++) {
              if (btn_pressed[lane]) {
                  btn_pressed[lane] = false;
                  for (int i = 0; i < note_count; i++) {
                      if (beatmap[i].lane == lane && !beatmap[i].hit && beatmap[i].active) {

                          int32_t time_diff = abs((int32_t)beatmap[i].hit_time - (int32_t)frame_time);

                          /* Ignore presses outside the hit window; keep the note. */
                          if (time_diff > GREAT_WINDOW_MS) {
                              continue;
                          }

                          if (time_diff <= PERFECT_WINDOW_MS) {
                              Fever_AwardHit(true);
                              combo++;
                              Show_Hit_Feedback("PERFECT!");
                              if (combo > max_combo) max_combo = combo;
                              Update_RGB_By_Combo(combo);
                              Play_Buzzer(beatmap[i].freq); // เล่นเสียง Buzzer
                          }
                          else if (time_diff <= GREAT_WINDOW_MS) {
                              Fever_AwardHit(false);
                              combo++;
                              Show_Hit_Feedback("GREAT!");
                              if (combo > max_combo) max_combo = combo;
                              Update_RGB_By_Combo(combo);
                              Play_Buzzer(beatmap[i].freq); // เล่นเสียง Buzzer
                          }

                          Update_Combo_Display();

                          beatmap[i].hit = true;
                          beatmap[i].active = false;

                          break; // ทำลายลูปเพื่อจัดการโน้ตทีละตัว
                      }
                  }
              }
          }

          // Mark expired notes once; the renderer clears their previous pixels.
          for (int i = 0; i < note_count; ++i) {
              if (beatmap[i].hit) continue;
              int32_t remaining = (int32_t)beatmap[i].hit_time - (int32_t)frame_time;
              if (remaining < -GREAT_WINDOW_MS) {
                  beatmap[i].hit = true;
                  beatmap[i].active = false;
                  combo = 0;
                  Lives_Lose();
                  if (current_state == STATE_GAME_OVER) break;
                  Show_Hit_Feedback("MISS!");
                  Update_Combo_Display();
                  Update_RGB_By_Combo(combo);
              } else {
                  all_notes_done = false;
              }
          }

          /* Do not let normal completion overwrite GAME OVER on the last note. */
          if (current_state != STATE_PLAYING) continue;

          Notes_Render(frame_time);

          // วาดเส้น Hit Line ซ้ำเพื่อปิดรอยแหว่ง
          ILI9341_Draw_Horizontal_Line(COMBO_BORDER_WIDTH, HIT_LINE_Y,
              240 - 2 * COMBO_BORDER_WIDTH, RED);

          char score_buf[20];
          sprintf(score_buf, "SCORE:%06lu", score);
          ILI9341_Draw_Text(score_buf, 5, 10, WHITE, 2, BLACK);

          Update_Combo_Display();
          Fever_Draw();
          Combo_Border_Update();

          if (all_notes_done) {
              if (end_game_timer == 0) {
                  end_game_timer = HAL_GetTick(); // เริ่มจับเวลา
              }
              else if (HAL_GetTick() - end_game_timer >= 1500) { // รอ 1.5 วินาที
                  current_state = STATE_RESULT;
                  state_changed = true;
                  end_game_timer = 0; // รีเซ็ตตัวจับเวลาเตรียมไว้รอบหน้า
              }
          } else {
              end_game_timer = 0;
          }
      }

      HAL_Delay(10);
    }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 200;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 2;
  RCC_OscInitStruct.PLL.PLLR = 2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Activate the Over-Drive mode
  */
  if (HAL_PWREx_EnableOverDrive() != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_6) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
    uint32_t now = HAL_GetTick();
    uint32_t debounce_ms = (current_state == STATE_PLAYING) ? 20U : 200U;
    if (now - last_button_press < debounce_ms) {
        return;
    }
    last_button_press = now;

    // ** เปลี่ยน GPIO_PIN_x เป็นขาจริงของคุณ **
    uint8_t btn = 255;
    if (GPIO_Pin == GPIO_PIN_4) btn = 0;
    else if (GPIO_Pin == GPIO_PIN_3) btn = 1;
    else if (GPIO_Pin == GPIO_PIN_1) btn = 2;
    else if (GPIO_Pin == GPIO_PIN_0) btn = 3;

    if (btn == 255) return;

    if (current_state == STATE_START) {
        current_state = STATE_SELECT;
        state_changed = true;
    }
    else if (current_state == STATE_SELECT) {
        if (btn == 1) { // ลง
            selected_song = (selected_song + 1) % all_songs;
            state_changed = true;
        } else if (btn == 2) { // ขึ้น
            if (selected_song > 0) {
            	selected_song = (selected_song - 1) % all_songs;
            }
            else{
            	selected_song = all_songs - 1;
            }
            state_changed = true;
        } else if (btn == 0) { // ยืนยัน
            current_state = STATE_PLAYING;
            state_changed = true;
        } else if (btn == 3) {
            combo_border_enabled = !combo_border_enabled;
            state_changed = true;
        }
    }
    else if (current_state == STATE_RESULT || current_state == STATE_GAME_OVER) {
        current_state = STATE_SELECT;
        state_changed = true;
    }
    else if (current_state == STATE_PLAYING) {
        // แจ้งบอกลูป Main ว่าเลนนี้ถูกกดแล้ว
        btn_pressed[btn] = true;
    }
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim) {
    if (htim->Instance == TIM4) { // ตรวจสอบว่าเป็น Timer ที่เราใช้
        if (current_state == STATE_PLAYING) {
            // 1. อัปเดตตัวแปรเวลาของระบบ Global Time
            global_time++;

            /* Positions are computed once per main-loop frame, not in the ISR. */
        }
    }
}

/* USER CODE END 4 */

 /* MPU Configuration */

void MPU_Config(void)
{
  MPU_Region_InitTypeDef MPU_InitStruct = {0};

  /* Disables the MPU */
  HAL_MPU_Disable();

  /** Initializes and configures the Region and the memory to be protected
  */
  MPU_InitStruct.Enable = MPU_REGION_ENABLE;
  MPU_InitStruct.Number = MPU_REGION_NUMBER0;
  MPU_InitStruct.BaseAddress = 0x0;
  MPU_InitStruct.Size = MPU_REGION_SIZE_4GB;
  MPU_InitStruct.SubRegionDisable = 0x87;
  MPU_InitStruct.TypeExtField = MPU_TEX_LEVEL0;
  MPU_InitStruct.AccessPermission = MPU_REGION_NO_ACCESS;
  MPU_InitStruct.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  MPU_InitStruct.IsShareable = MPU_ACCESS_SHAREABLE;
  MPU_InitStruct.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
  MPU_InitStruct.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;

  HAL_MPU_ConfigRegion(&MPU_InitStruct);
  /* Enables the MPU */
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
