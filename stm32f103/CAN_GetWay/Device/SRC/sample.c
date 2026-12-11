#include "sample.h"

enum {
    TRIANGLE_HALF_PERIOD = 15,  //三角波的峰值
    TRIANGLE_PERIOD = 30,       //一轮共 30 个采样点
    TRIANGLE_STEP = 273,        //相邻采样值的升降幅度。15 × 273 = 4095
    CONSTANT_VALUE = 2048,      //固定值模式的输出
    STEP_LOW_COUNT = 10,        //阶跃模式保持低值的读取次数
    STEP_LOW_VALUE = 500,       //	阶跃切换前的输出
    STEP_HIGH_VALUE = 3500,     //阶跃切换后的输出
    SAMPLE_MASK = 0x0FFF        //用按位与保留随机数的低 12 位，把输出限制在 0～4095
};

static const uint32_t noise_seed = UINT32_C(0x12345678);    //伪随机序列的固定起点

static SampleSource current_source;     //当前选了哪一种数据源
static uint16_t triangle_phase;         //下一次读取三角波时，从周期里的哪个位置取值
static uint16_t step_count;             //已经输出了几次阶跃低值
static uint32_t noise_state;            //伪随机生成器的当前状态。初始化时取 noise_seed，每读一次噪声就更新一次

void sample_init(SampleSource source)
{
    current_source = source;
    triangle_phase = 0;
    step_count = 0;
    noise_state = noise_seed;
}

static uint16_t read_triangle(void)
{
    uint16_t level = triangle_phase;

    if (level > TRIANGLE_HALF_PERIOD) {
        level = TRIANGLE_PERIOD - level;
    }

    ++triangle_phase;
    if (triangle_phase == TRIANGLE_PERIOD) {
        triangle_phase = 0;
    }

    return (uint16_t)(level * TRIANGLE_STEP);
}

static uint16_t read_step(void)
{
    if (step_count < STEP_LOW_COUNT) {
        ++step_count;
        return STEP_LOW_VALUE;
    }

    return STEP_HIGH_VALUE;
}

static uint16_t read_noise(void)
{
    /* xorshift32：从同一个种子出发，生成同一组样本。 */
    noise_state ^= noise_state << 13;
    noise_state ^= noise_state >> 17;
    noise_state ^= noise_state << 5;

    return (uint16_t)(noise_state & SAMPLE_MASK);
}

bool sample_read(uint16_t *value)
{
    switch (current_source) {
    case SAMPLE_SOURCE_TRIANGLE:
        *value = read_triangle();
        return true;

    case SAMPLE_SOURCE_CONSTANT:
        *value = CONSTANT_VALUE;
        return true;

    case SAMPLE_SOURCE_STEP:
        *value = read_step();
        return true;

    case SAMPLE_SOURCE_NOISE:
        *value = read_noise();
        return true;

    case SAMPLE_SOURCE_ADC:
    default:
        return false;
    }
}