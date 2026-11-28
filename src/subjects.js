export function validateSubject(subject, allowWildcards = false) {
    if (typeof subject !== "string" || subject.length === 0) {
        throw new Error("subject must be a non-empty string");
    }
    if (/\s/.test(subject)) {
        throw new Error(`subject contains whitespace: ${subject}`);
    }
    const tokens = subject.split(".");
    for (let index = 0; index < tokens.length; index += 1) {
        const token = tokens[index];
        if (token.length === 0) {
            throw new Error(`subject contains an empty token: ${subject}`);
        }
        if (!allowWildcards && (token.includes("*") || token.includes(">"))) {
            throw new Error(`subject must not contain wildcards: ${subject}`);
        }
        if (token === ">") {
            if (index !== tokens.length - 1) {
                throw new Error("the > wildcard must be the final token");
            }
            continue;
        }
        if (token.includes(">")) {
            throw new Error("the > wildcard must occupy an entire token");
        }
        if (token.includes("*") && token !== "*") {
            throw new Error("the * wildcard must occupy an entire token");
        }
    }
}
export function isValidSubject(subject) {
    try {
        validateSubject(subject, false);
        return true;
    }
    catch {
        return false;
    }
}
export function isValidSubjectPattern(pattern) {
    try {
        validateSubject(pattern, true);
        return true;
    }
    catch {
        return false;
    }
}
export function subjectMatches(pattern, subject) {
    const patternTokens = pattern.split(".");
    const subjectTokens = subject.split(".");
    let patternIndex = 0;
    let subjectIndex = 0;
    while (patternIndex < patternTokens.length) {
        const token = patternTokens[patternIndex];
        if (token === ">") {
            return subjectIndex < subjectTokens.length;
        }
        if (subjectIndex >= subjectTokens.length) {
            return false;
        }
        if (token !== "*" && token !== subjectTokens[subjectIndex]) {
            return false;
        }
        patternIndex += 1;
        subjectIndex += 1;
    }
    return subjectIndex === subjectTokens.length;
}
export function matchesSubject(pattern, subject) {
    return subjectMatches(pattern, subject);
}
export function subjectMatchesAny(patterns, subject) {
    return patterns.some((pattern) => subjectMatches(pattern, subject));
}
export function subjectsOverlap(left, right) {
    const leftTokens = left.split(".");
    const rightTokens = right.split(".");
    let leftIndex = 0;
    let rightIndex = 0;
    while (leftIndex < leftTokens.length &&
        rightIndex < rightTokens.length) {
        const leftToken = leftTokens[leftIndex];
        const rightToken = rightTokens[rightIndex];
        if (leftToken === ">" || rightToken === ">") {
            const otherHasToken = leftToken === ">"
                ? rightIndex < rightTokens.length
                : leftIndex < leftTokens.length;
            return otherHasToken;
        }
        if (leftToken !== "*" &&
            rightToken !== "*" &&
            leftToken !== rightToken) {
            return false;
        }
        leftIndex += 1;
        rightIndex += 1;
    }
    return leftIndex === leftTokens.length && rightIndex === rightTokens.length;
}
export function filtersOverlap(leftFilters, rightFilters) {
    return leftFilters.some((left) => rightFilters.some((right) => subjectsOverlap(left, right)));
}
