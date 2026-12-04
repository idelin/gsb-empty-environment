import type { LabelSelector, LabelSelectorRequirement } from "./types.js";

/**
 * Minimal Kubernetes label selector semantics: matchLabels (equality based)
 * plus matchExpressions with In / NotIn / Exists / DoesNotExist.
 */
export function matchesSelector(
  selector: LabelSelector | undefined,
  labels: Record<string, string> | undefined,
): boolean {
  if (!selector) {
    return true;
  }
  const actual = labels ?? {};

  if (selector.matchLabels) {
    for (const [key, value] of Object.entries(selector.matchLabels)) {
      if (actual[key] !== value) {
        return false;
      }
    }
  }

  if (selector.matchExpressions) {
    for (const requirement of selector.matchExpressions) {
      if (!matchesRequirement(requirement, actual)) {
        return false;
      }
    }
  }

  return true;
}

function matchesRequirement(
  requirement: LabelSelectorRequirement,
  labels: Record<string, string>,
): boolean {
  const hasKey = Object.prototype.hasOwnProperty.call(labels, requirement.key);
  const values = requirement.values ?? [];
  switch (requirement.operator) {
    case "In":
      return hasKey && values.includes(labels[requirement.key]);
    case "NotIn":
      return !hasKey || !values.includes(labels[requirement.key]);
    case "Exists":
      return hasKey;
    case "DoesNotExist":
      return !hasKey;
    default:
      return false;
  }
}
