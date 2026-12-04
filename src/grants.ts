import type {
  GroupKind,
  ReferenceGrant,
  ReferenceGrantFrom,
  ReferenceGrantTo,
} from "./types.js";

export const HTTP_ROUTE_GROUP_KIND: GroupKind = {
  group: "gateway.networking.k8s.io",
  kind: "HTTPRoute",
};

export const SERVICE_GROUP_KIND: GroupKind = {
  group: "",
  kind: "Service",
};

/**
 * Index of every ReferenceGrant, keyed by the namespace the grant lives in
 * (which must be the target namespace of the cross-namespace reference).
 */
export class GrantRegistry {
  private readonly grantsByNamespace = new Map<string, ReferenceGrant[]>();

  constructor(grants: ReferenceGrant[]) {
    for (const grant of grants) {
      const existing = this.grantsByNamespace.get(grant.metadata.namespace) ?? [];
      existing.push(grant);
      this.grantsByNamespace.set(grant.metadata.namespace, existing);
    }
  }

  /**
   * A reference is permitted when at least one grant in the target namespace
   * has a matching `from` entry AND a matching `to` entry in the same grant.
   * A `to` entry without a name wildcards every object of its group/kind.
   */
  isReferencePermitted(input: {
    fromGroup: string;
    fromKind: string;
    fromNamespace: string;
    toGroup: string;
    toKind: string;
    toName: string;
    toNamespace: string;
  }): boolean {
    const grants = this.grantsByNamespace.get(input.toNamespace) ?? [];
    return grants.some(
      (grant) =>
        grant.spec.from.some((entry) => this.matchesFrom(entry, input)) &&
        grant.spec.to.some((entry) => this.matchesTo(entry, input)),
    );
  }

  private matchesFrom(entry: ReferenceGrantFrom, input: {
    fromGroup: string;
    fromKind: string;
    fromNamespace: string;
  }): boolean {
    return (
      entry.group === input.fromGroup &&
      entry.kind === input.fromKind &&
      entry.namespace === input.fromNamespace
    );
  }

  private matchesTo(entry: ReferenceGrantTo, input: {
    toGroup: string;
    toKind: string;
    toName: string;
  }): boolean {
    if (entry.group !== input.toGroup || entry.kind !== input.toKind) {
      return false;
    }
    // Empty name means the grant applies to every object of this group/kind.
    return entry.name === undefined || entry.name === "" || entry.name === input.toName;
  }
}
