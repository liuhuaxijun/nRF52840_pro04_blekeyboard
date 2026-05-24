#include <errno.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "battery.h"

/*
 * 电池电量检测模块。
 *
 * 硬件路径：
 *   VBAT -> R6/R8 分压 -> BAT_ADC -> nRF52840 AIN7
 *   BAT_ADC_EN -> 控制 Q1 -> 只在采样时接通分压下端
 *
 * 软件路径：
 *   battery_init()
 *     -> 配置 ADC 和 BAT_ADC_EN GPIO
 *     -> 启动 delayable work
 *     -> battery_sample_work_handler() 周期采样
 *
 * 这个模块只负责估算电池电压/百分比，不负责充电状态；
 * 充电/满电状态由 ip5306.c 读取 IP5306 寄存器完成。
 */
LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

/* DTS 中的 vbatt 节点描述了 ADC 通道和分压使能 GPIO。 */
#define VBATT_NODE DT_NODELABEL(vbatt)

#if !DT_NODE_HAS_STATUS(VBATT_NODE, okay)
#error "vbatt voltage-divider node must be enabled"
#endif

/* 第一版采用单节锂电粗略范围：3.3V 视为低电，4.2V 视为满电。 */
#define BATTERY_EMPTY_MV 3300
#define BATTERY_FULL_MV 4200

#if CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR <= 0
#error "CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR must be greater than zero"
#endif

/* 从 devicetree 生成 ADC/GPIO 描述，后续不需要在 C 里硬编码引脚。 */
static const struct adc_dt_spec vbatt_adc = ADC_DT_SPEC_GET_BY_IDX(VBATT_NODE, 0);
static const struct gpio_dt_spec vbatt_power = GPIO_DT_SPEC_GET(VBATT_NODE, power_gpios);

/* Zephyr 延迟 work，用来定时执行电池采样，不需要自己写 while 循环线程。 */
static struct k_work_delayable battery_sample_work;
/* 保存最近一次 ADC 原始值，主要用于调试日志。 */
static int16_t adc_raw;
/* 防止 battery_init() 被重复调用导致 work 重复初始化。 */
static atomic_t initialized;
/* -1 表示还没有拿到有效采样值。 */
static atomic_t voltage_mv_latest = ATOMIC_INIT(-1);
static atomic_t level_percent_latest = ATOMIC_INIT(-1);

static int voltage_to_percent_10(int32_t voltage_mv)
{
	int32_t bucket;

	/* 电压低于下限时直接报 0%，避免出现负数百分比。 */
	if (voltage_mv <= BATTERY_EMPTY_MV) {
		return 0;
	}

	/* 电压高于满电阈值时直接报 100%，避免超过 100%。 */
	if (voltage_mv >= BATTERY_FULL_MV) {
		return 100;
	}

	/* 第一版只估算 10% 档位，避免伪装成高精度电量计。 */
	bucket = ((voltage_mv - BATTERY_EMPTY_MV) * 10 + 450) /
		 (BATTERY_FULL_MV - BATTERY_EMPTY_MV);

	return bucket * 10;
}

static int battery_sample_mv(int32_t *vbat_mv, int32_t *adc_mv_out)
{
	/*
	 * adc_sequence 描述“一次 ADC 采样怎么做”。
	 * adc_sequence_init_dt() 会根据 DTS 里的 gain/reference/resolution
	 * 自动填充大部分字段。
	 */
	struct adc_sequence sequence = { 0 };
	int32_t adc_mv;
	int err;

	/* 只在采样时打开分压电路，避免电池长期漏电。 */
	err = gpio_pin_set_dt(&vbatt_power, 1);
	if (err) {
		return err;
	}

	/*
	 * 分压电路打开后，BAT_ADC 节点和 C29 需要一点时间稳定。
	 * 如果这里等待太短，第一次采样可能偏低或抖动。
	 */
	k_sleep(K_MSEC(CONFIG_KBD_BATTERY_ADC_ENABLE_SETTLE_MS));

	/* 根据 DTS 里的 ADC channel 参数初始化本次采样配置。 */
	err = adc_sequence_init_dt(&vbatt_adc, &sequence);
	if (err) {
		goto out_disable_divider;
	}

	/* Zephyr ADC 驱动会把原始采样值写入这个 buffer。 */
	sequence.buffer = &adc_raw;
	sequence.buffer_size = sizeof(adc_raw);

	/* 真正触发一次 ADC 转换。 */
	err = adc_read_dt(&vbatt_adc, &sequence);
	if (err) {
		goto out_disable_divider;
	}

	/*
	 * adc_raw_to_millivolts_dt() 把 ADC 原始码值转换成 BAT_ADC 节点电压。
	 * 注意：这里得到的是分压后的电压，不是电池原始 VBAT。
	 */
	adc_mv = adc_raw;
	err = adc_raw_to_millivolts_dt(&vbatt_adc, &adc_mv);
	if (err) {
		goto out_disable_divider;
	}

	*adc_mv_out = adc_mv;
	/* 使用板级校准比例，把 BAT_ADC 电压还原成 VBAT。 */
	*vbat_mv = (int32_t)(((int64_t)adc_mv *
			      CONFIG_KBD_BATTERY_ADC_SCALE_NUMERATOR +
			      (CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR / 2)) /
			     CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR);

out_disable_divider:
	{
		int gpio_err = gpio_pin_set_dt(&vbatt_power, 0);

		/*
		 * 无论采样中途哪里失败，都要尽量关闭分压电路。
		 * 如果采样本身没错但关闭 GPIO 失败，就把 GPIO 错误返回出去。
		 */
		if (!err && gpio_err) {
			err = gpio_err;
		}
	}

	return err;
}

static void battery_sample_work_handler(struct k_work *work)
{
	/* vbat_mv 是还原后的电池电压；adc_mv 是 BAT_ADC 节点电压。 */
	int32_t vbat_mv;
	int32_t adc_mv;
	int level_percent;
	int err;

	ARG_UNUSED(work);

	err = battery_sample_mv(&vbat_mv, &adc_mv);
	if (err) {
		LOG_WRN("Battery sample failed: %d", err);
		goto out_reschedule;
	}

	level_percent = voltage_to_percent_10(vbat_mv);
	/*
	 * 使用 atomic 保存最新值，其他线程读取时不需要加锁。
	 * 这里保存的是“最近一次有效采样”，采样失败不会覆盖旧值。
	 */
	atomic_set(&voltage_mv_latest, vbat_mv);
	atomic_set(&level_percent_latest, level_percent);

	if (IS_ENABLED(CONFIG_KBD_BATTERY_DEBUG_LOG)) {
		LOG_INF("battery raw=%d adc_mv=%d vbat_mv=%d level=%d%%",
			adc_raw, adc_mv, vbat_mv, level_percent);
	}

out_reschedule:
	/* 无论采样成功还是失败，都继续安排下一次采样。 */
	(void)k_work_reschedule(&battery_sample_work,
		K_MSEC(CONFIG_KBD_BATTERY_SAMPLE_INTERVAL_MS));
}

int battery_get_level_percent(void)
{
	/* 返回 -1 表示 battery_init 后还没有完成第一次有效采样。 */
	return atomic_get(&level_percent_latest);
}

int battery_get_voltage_mv(void)
{
	/* 返回最近一次估算出的 VBAT，单位 mV；未采样成功前为 -1。 */
	return atomic_get(&voltage_mv_latest);
}

int battery_init(void)
{
	int err;

	/*
	 * atomic_cas(old=false,new=true) 成功表示本次调用拿到初始化权。
	 * 如果已经初始化过，直接返回 0，避免重复创建/调度 work。
	 */
	if (atomic_cas(&initialized, false, true) == false) {
		return 0;
	}

	/* 检查 ADC 控制器是否已经由 Zephyr 设备模型初始化完成。 */
	if (!adc_is_ready_dt(&vbatt_adc)) {
		LOG_ERR("Battery ADC is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	/* 配置 AIN7 对应的 ADC channel：增益、参考源、分辨率等来自 DTS。 */
	err = adc_channel_setup_dt(&vbatt_adc);
	if (err) {
		LOG_ERR("Battery ADC channel setup failed: %d", err);
		goto out_uninit;
	}

	/* BAT_ADC_EN 所在的 GPIO port 也必须 ready，否则不能控制分压电路。 */
	if (!device_is_ready(vbatt_power.port)) {
		LOG_ERR("Battery ADC enable GPIO is not ready");
		err = -ENODEV;
		goto out_uninit;
	}

	/* 默认关闭分压电路；只有 battery_sample_mv() 采样时才临时打开。 */
	err = gpio_pin_configure_dt(&vbatt_power, GPIO_OUTPUT_INACTIVE);
	if (err) {
		LOG_ERR("Battery ADC enable GPIO setup failed: %d", err);
		goto out_uninit;
	}

	/*
	 * 初始化“可延迟 work”：这里只是绑定处理函数，还没有真正执行。
	 * 下一行 K_NO_WAIT 会立刻安排第一次采样。
	 */
	k_work_init_delayable(&battery_sample_work, battery_sample_work_handler);
	(void)k_work_schedule(&battery_sample_work, K_NO_WAIT);

	LOG_INF("Battery monitor initialized, sample interval: %d ms",
		CONFIG_KBD_BATTERY_SAMPLE_INTERVAL_MS);

	return 0;

out_uninit:
	/* 初始化失败时撤销 initialized 标记，允许后续再次尝试初始化。 */
	atomic_set(&initialized, false);
	return err;
}
