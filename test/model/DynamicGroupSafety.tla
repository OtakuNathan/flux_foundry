---- MODULE DynamicGroupSafety ----
EXTENDS DynamicGroup, Naturals, FiniteSets
VARIABLES n, width, policy, started, pending, success, failed, decision, delivered, cancelled
vars == <<state,event,n,width,policy,started,pending,success,failed,decision,delivered,cancelled>>
Setup == /\ Init /\ n \in 0..4 /\ width \in 1..4 /\ policy \in {"all","any","settled"}
         /\ started = 0 /\ pending = {} /\ success = {} /\ failed = {}
         /\ decision = 0 /\ delivered = 0 /\ cancelled = FALSE
Complete(i, ok) ==
    /\ pending' = pending \ {i}
    /\ success' = IF ok THEN success \cup {i} ELSE success
    /\ failed' = IF ok THEN failed ELSE failed \cup {i}
    /\ decision' = IF decision = 0 /\ ((policy = "any" /\ ok) \/ (policy = "all" /\ ~ok))
                   THEN i ELSE decision
    /\ UNCHANGED <<state,event,started,delivered,cancelled>>
Act(e) == Next /\ event' = e
Schedule ==
    /\ Act("Launch") /\ decision = 0 /\ started < n /\ Cardinality(pending) < width
    /\ started' = started + 1 /\ pending' = pending \cup {started'}
    /\ UNCHANGED <<success,failed,decision,delivered,cancelled>>
Commit ==
    /\ \/ /\ Act("Win") /\ policy = "any" /\ decision # 0
       \/ /\ Act("Drain") /\ pending = {}
       \/ /\ Act("Finish") /\ started = n /\ pending = {} /\ decision = 0
       \/ Act("Cancel")
    /\ cancelled' = (event' = "Cancel")
    /\ delivered' = delivered + 1
    /\ UNCHANGED <<started,pending,success,failed,decision>>
Stop == /\ Act("Fail") /\ decision # 0 /\ policy = "all"
        /\ UNCHANGED <<started,pending,success,failed,decision,delivered,cancelled>>
Step == /\ UNCHANGED <<n,width,policy>>
        /\ (Schedule \/ Commit \/ Stop \/ (\E i \in pending, ok \in BOOLEAN: Complete(i,ok)))
Run == Setup /\ [][Step]_vars /\ WF_vars(Step)
Safe == /\ TypeOK /\ started <= n /\ Cardinality(pending) <= width
        /\ pending \cup success \cup failed = 1..started
        /\ Cardinality(pending) + Cardinality(success) + Cardinality(failed) = started
        /\ delivered \in 0..1 /\ (delivered = 1) = (state = "Closed")
        /\ (event = "Win" => decision \in success)
        /\ (event = "Drain" => decision \in failed /\ pending = {})
        /\ (event = "Finish" => started = n /\ pending = {} /\
            (policy = "any" => success = {}) /\ (policy = "all" => failed = {}))
        /\ (state = "Closed" /\ pending # {} => cancelled \/ event = "Win")
EventuallyDrained == <>(state = "Closed" /\ pending = {})
====
