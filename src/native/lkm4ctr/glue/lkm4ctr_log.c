// SPDX-License-Identifier: GPL-2.0
/*
 * Ring-buffer log implementation for lkm4ctr_log.h. See that header for why
 * the buffer exists and why it is safe in atomic context.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/ktime.h>

#include "lkm4ctr_log.h"

struct droid_log_entry {
	u64	timestamp_ns;
	u8	level;
	char	tag[LKM4CTR_LOG_TAG_MAX];
	char	msg[LKM4CTR_LOG_LINE_MAX];
};

static struct droid_log_entry droid_log_ring[LKM4CTR_LOG_CAPACITY];
/* Index the next write lands on; entries wrap once full. */
static unsigned int droid_log_head;
/* Entries ever written, capped at capacity for iteration. */
static unsigned int droid_log_count;
static DEFINE_SPINLOCK(droid_log_lock);

static const char *droid_log_level_str(u8 level)
{
	switch (level) {
	case LKM4CTR_LOG_WARN:
		return "warn";
	case LKM4CTR_LOG_ERR:
		return "error";
	default:
		return "info";
	}
}

void lkm4ctr_log(const char *tag, enum lkm4ctr_log_level level,
		 const char *fmt, ...)
{
	struct droid_log_entry *e;
	unsigned long flags;
	va_list args;

	spin_lock_irqsave(&droid_log_lock, flags);
	e = &droid_log_ring[droid_log_head];
	e->timestamp_ns = ktime_get_boottime_ns();
	e->level = (u8)level;
	strscpy(e->tag, tag ? tag : "lkm4ctr", sizeof(e->tag));

	va_start(args, fmt);
	vsnprintf(e->msg, sizeof(e->msg), fmt, args);
	va_end(args);

	droid_log_head = (droid_log_head + 1) % LKM4CTR_LOG_CAPACITY;
	if (droid_log_count < LKM4CTR_LOG_CAPACITY)
		droid_log_count++;
	spin_unlock_irqrestore(&droid_log_lock, flags);

#ifdef CONFIG_LKM4CTR_LOG_DMESG
	switch (level) {
	case LKM4CTR_LOG_WARN:
		pr_warn("lkm4ctr: %s: %s\n", tag ? tag : "lkm4ctr", e->msg);
		break;
	case LKM4CTR_LOG_ERR:
		pr_err("lkm4ctr: %s: %s\n", tag ? tag : "lkm4ctr", e->msg);
		break;
	default:
		pr_info("lkm4ctr: %s: %s\n", tag ? tag : "lkm4ctr", e->msg);
		break;
	}
#endif
}
EXPORT_SYMBOL_GPL(lkm4ctr_log);

static size_t droid_log_entry_len(const struct droid_log_entry *e)
{
	return snprintf(NULL, 0, "[%llu.%06llu][%s][%s] %s\n",
			e->timestamp_ns / NSEC_PER_SEC,
			(e->timestamp_ns % NSEC_PER_SEC) / NSEC_PER_USEC,
			e->tag, droid_log_level_str(e->level), e->msg);
}

/*
 * Render matching entries, newest lines first if they do not all fit.
 *
 * The whole scan runs under the spinlock and formats straight into @buf: @buf
 * is a plain kernel buffer (no page faults) and the work is bounded by
 * LKM4CTR_LOG_CAPACITY fixed-size entries, like printk's own logbuf.
 *
 * Pass 1 walks newest -> oldest and counts how many recent matching entries
 * fit in @buflen. Pass 2 computes the true total size of every matching entry
 * so a caller that grows @buf and retries can recover the whole log. Pass 3
 * renders the kept tail, oldest first within that subset.
 */
size_t lkm4ctr_log_snprintf(const char *tag, char *buf, size_t buflen)
{
	unsigned long flags;
	unsigned int i, start, n;
	unsigned int keep = 0, matched = 0, skip;
	size_t total_needed = 0, kept_len = 0, pos = 0;

	spin_lock_irqsave(&droid_log_lock, flags);
	n = droid_log_count;
	start = (droid_log_head + LKM4CTR_LOG_CAPACITY - n) % LKM4CTR_LOG_CAPACITY;

	/* Pass 1 (newest -> oldest): how many recent matches fit. */
	for (i = 0; i < n; i++) {
		unsigned int idx = (start + (n - 1 - i)) % LKM4CTR_LOG_CAPACITY;
		struct droid_log_entry *e = &droid_log_ring[idx];
		size_t len;

		if (tag && strcmp(tag, e->tag))
			continue;

		len = droid_log_entry_len(e);
		if (kept_len + len >= buflen)
			break;
		kept_len += len;
		keep++;
	}

	/* Pass 2 (oldest -> newest): true total size of all matches. */
	for (i = 0; i < n; i++) {
		unsigned int idx = (start + i) % LKM4CTR_LOG_CAPACITY;
		struct droid_log_entry *e = &droid_log_ring[idx];

		if (tag && strcmp(tag, e->tag))
			continue;
		total_needed += droid_log_entry_len(e);
		matched++;
	}

	/* Pass 3: render the kept newest subset, oldest first. */
	skip = matched > keep ? matched - keep : 0;
	matched = 0;
	for (i = 0; i < n && matched < skip + keep; i++) {
		unsigned int idx = (start + i) % LKM4CTR_LOG_CAPACITY;
		struct droid_log_entry *e = &droid_log_ring[idx];

		if (tag && strcmp(tag, e->tag))
			continue;
		if (matched++ < skip)
			continue;

		pos += scnprintf(buf + pos, pos < buflen ? buflen - pos : 0,
				  "[%llu.%06llu][%s][%s] %s\n",
				  e->timestamp_ns / NSEC_PER_SEC,
				  (e->timestamp_ns % NSEC_PER_SEC) / NSEC_PER_USEC,
				  e->tag, droid_log_level_str(e->level), e->msg);
	}
	spin_unlock_irqrestore(&droid_log_lock, flags);

	return total_needed;
}
EXPORT_SYMBOL_GPL(lkm4ctr_log_snprintf);
