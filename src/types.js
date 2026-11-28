export const RetentionPolicy = {
    Limits: "limits",
    Interest: "interest",
    WorkQueue: "workqueue",
    LimitsPolicy: "limits",
    InterestPolicy: "interest",
    WorkQueuePolicy: "workqueue",
};
export const DiscardPolicy = {
    Old: "old",
    New: "new",
    DiscardOld: "old",
    DiscardNew: "new",
};
export const AckPolicy = {
    None: "none",
    Explicit: "explicit",
    All: "all",
    AckNone: "none",
    AckExplicit: "explicit",
    AckAll: "all",
};
export const DeliverPolicy = {
    All: "all",
    Last: "last",
    New: "new",
    ByStartSequence: "by_start_sequence",
    ByStartTime: "by_start_time",
    LastPerSubject: "last_per_subject",
    DeliverAll: "all",
    DeliverLast: "last",
    DeliverNew: "new",
    DeliverByStartSeq: "by_start_sequence",
    DeliverByStartSequence: "by_start_sequence",
    DeliverByStartTime: "by_start_time",
    DeliverLastPerSubject: "last_per_subject",
};
export const Limits = RetentionPolicy.Limits;
export const Interest = RetentionPolicy.Interest;
export const WorkQueue = RetentionPolicy.WorkQueue;
export const LimitsPolicy = RetentionPolicy.Limits;
export const InterestPolicy = RetentionPolicy.Interest;
export const WorkQueuePolicy = RetentionPolicy.WorkQueue;
export const DiscardOld = DiscardPolicy.Old;
export const DiscardNew = DiscardPolicy.New;
export const DiscardOldPolicy = DiscardPolicy.Old;
export const DiscardNewPolicy = DiscardPolicy.New;
export const AckNone = AckPolicy.None;
export const AckExplicit = AckPolicy.Explicit;
export const AckAll = AckPolicy.All;
export const AckNonePolicy = AckPolicy.None;
export const AckExplicitPolicy = AckPolicy.Explicit;
export const AckAllPolicy = AckPolicy.All;
export const DeliverAll = DeliverPolicy.All;
export const DeliverLast = DeliverPolicy.Last;
export const DeliverNew = DeliverPolicy.New;
export const DeliverByStartSeq = DeliverPolicy.ByStartSequence;
export const DeliverByStartSequence = DeliverPolicy.ByStartSequence;
export const DeliverLastPerSubject = DeliverPolicy.LastPerSubject;
