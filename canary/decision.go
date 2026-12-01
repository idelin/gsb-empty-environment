package canary

import (
	"fmt"
	"time"
)

func (c *Controller) closeWindowLocked(now time.Time) error {
	stage := c.cfg.Stages[c.stageIndex]

	windowElapsed := now.Sub(c.analyzeStart)
	c.analyzeTotal += windowElapsed
	nBase, nCan := c.countSamplesLocked()

	report := &AnalysisReport{
		StageIndex:        c.stageIndex,
		WindowIndex:       c.windowIdx,
		At:                now,
		CompositeRequired: c.cfg.CompositePassWeight,
	}

	// Sample and duration gates: never pass on weak evidence.
	insufficient := nBase < stage.MinSamples || nCan < stage.MinSamples ||
		c.analyzeTotal < stage.MinObservation

	verdicts := evaluateMetrics(c.cfg.Metrics, c.samples)
	report.Verdicts = verdicts

	var totalSoftWeight, passedSoftWeight float64
	for i := range verdicts {
		v := &verdicts[i]
		if v.Insufficient {
			insufficient = true
			report.InsufficientMetrics = append(report.InsufficientMetrics, v.MetricName)
		}
		if !v.Hard {
			totalSoftWeight += c.cfg.Metrics[i].Weight
			if v.Pass && !v.Insufficient {
				passedSoftWeight += c.cfg.Metrics[i].Weight
			}
		}
	}
	if totalSoftWeight > 0 {
		report.CompositePassFraction = passedSoftWeight / totalSoftWeight
	}

	if insufficient {
		// Extend observation until the stage budget is exhausted, then
		// park for human intervention rather than guessing.
		if c.analyzeTotal >= c.cfg.MaxAnalyzeDuration {
			report.Decision = WindowInsufficient
			c.lastReport = report
			c.log(EventWindowClosed, fmt.Sprintf("window %d insufficient, budget exhausted", c.windowIdx))
			c.pauseLocked(now, "sample or duration gates unmet before stage timeout")
			return nil
		}
		report.Decision = WindowInsufficient
		c.lastReport = report
		c.log(EventWindowClosed, fmt.Sprintf("window %d insufficient, extending observation", c.windowIdx))
		c.log(EventWindowExtended, "gates unmet: min samples or min observation")
		c.openNextWindowLocked(now)
		return nil
	}

	// Hard guardrails: one failure rolls back immediately even if the
	// soft metrics would have passed.
	for _, v := range verdicts {
		if v.Hard && !v.Pass {
			report.Decision = WindowFail
			report.HardFailed = v.MetricName
			c.lastReport = report
			c.log(EventWindowClosed, fmt.Sprintf("hard guardrail %s failed p=%g", v.MetricName, v.P))
			c.rollbackLocked(now, "hard guardrail failed: "+v.MetricName)
			return nil
		}
	}

	// Soft per-metric consecutive-failure accounting.
	softTripped := ""
	for i := range verdicts {
		v := &verdicts[i]
		spec := &c.cfg.Metrics[i]
		if v.Hard {
			continue
		}
		if !v.Pass {
			c.softConsecutive[v.MetricName]++
			if c.softConsecutive[v.MetricName] >= spec.SoftConsecutiveLimit && softTripped == "" {
				softTripped = v.MetricName
			}
		} else {
			c.softConsecutive[v.MetricName] = 0
		}
	}

	// Weighted composite verdict across soft metrics. A window only counts
	// as a composite failure when at least one soft metric actually failed;
	// insufficient metrics are handled by the evidence gates above.
	softFailurePresent := false
	for i := range verdicts {
		if !verdicts[i].Hard && !verdicts[i].Pass && !verdicts[i].Insufficient {
			softFailurePresent = true
		}
	}
	compositePass := !softFailurePresent ||
		report.CompositePassFraction >= c.cfg.CompositePassWeight
	if !compositePass {
		c.compositeFails++
	} else {
		c.compositeFails = 0
	}

	if softTripped != "" {
		report.Decision = WindowFail
		report.SoftLimitExceeded = softTripped
		spec := c.findMetric(softTripped)
		c.lastReport = report
		c.log(EventWindowClosed, fmt.Sprintf("soft metric %s consecutive limit reached", softTripped))
		if spec != nil && spec.SoftAction == SoftRollback {
			c.rollbackLocked(now, "soft metric rollback threshold: "+softTripped)
		} else {
			c.pauseLocked(now, "soft metric requires manual review: "+softTripped)
		}
		return nil
	}

	if c.compositeFails >= c.cfg.CompositeConsecutiveLimit {
		report.Decision = WindowFail
		report.CompositeExceeded = true
		c.lastReport = report
		c.log(EventWindowClosed, "weighted composite consecutive limit reached")
		if c.cfg.CompositeAction == SoftRollback {
			c.rollbackLocked(now, "composite rollback threshold reached")
		} else {
			c.pauseLocked(now, "composite quality below threshold, manual review required")
		}
		return nil
	}

	if !compositePass {
		// The window failed but no consecutive-action threshold has been
		// reached yet: keep observing instead of promoting on bad evidence.
		report.Decision = WindowFail
		c.lastReport = report
		c.log(EventWindowClosed, fmt.Sprintf("window %d failed, awaiting recovery window", c.windowIdx))
		c.openNextWindowLocked(now)
		return nil
	}

	// All gates passed: promote to the next stage or complete.
	report.Decision = WindowPass
	c.lastReport = report
	c.log(EventWindowClosed, fmt.Sprintf("window %d passed, promoting", c.windowIdx))
	c.state = Promoting
	c.log(EventPromoted, fmt.Sprintf("stage %d analysis succeeded", c.stageIndex))
	c.completePromotionLocked(now)
	return nil
}
