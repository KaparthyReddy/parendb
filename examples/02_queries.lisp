(create-table people (id int) (name text) (age int))
(insert-all people '((1 "ann" 31) (2 "bob" 25) (3 "cy" 47) (4 "di" 25) (5 "ed" 38)))

(print (select people :cols (name) :where (> age 30)))
(print (select people :cols (name age) :order age))
(print (select people :cols (name age) :order age :desc t :limit 2))
(print (select people :cols (id) :limit 2 :offset 1))
(print (select people :cols (id (* age 2)) :where (= id 2)))
(print (select people :id 3))
(print (count people :where (= age 25)))

(define (older-than n)
  (select people :cols (name) :where (> age n)))
(print (older-than 40))
(print (older-than 30))

(print (let ((lo 26) (hi 40))
         (select people :cols (id) :where (and (> age lo) (< age hi)))))

(print (schema people))
(print (tables))
