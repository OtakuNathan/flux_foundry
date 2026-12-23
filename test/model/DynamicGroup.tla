\* GENERATED from dynamic_group.inc -- DO NOT EDIT
\* Extend DynamicGroup in a separate module for business properties.
---- MODULE DynamicGroup ----

VARIABLES state, event

States == {"Running", "Stopping", "Closed"}
Events == {"Launch", "Fail", "Drain", "Win", "Finish", "Cancel"}
AllowedTerminals == {"Closed"}

Init == state = "Running" /\ event = "NONE"

Next ==
  \/ /\ state = "Running" /\ state' = "Running" /\ event' = "Launch"
  \/ /\ state = "Running" /\ state' = "Stopping" /\ event' = "Fail"
  \/ /\ state = "Stopping" /\ state' = "Closed" /\ event' = "Drain"
  \/ /\ state = "Running" /\ state' = "Closed" /\ event' = "Win"
  \/ /\ state = "Running" /\ state' = "Closed" /\ event' = "Finish"
  \/ /\ state = "Running" /\ state' = "Closed" /\ event' = "Cancel"
  \/ /\ state = "Stopping" /\ state' = "Closed" /\ event' = "Cancel"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
